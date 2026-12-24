#include "ui/MarkdownRenderer.hpp"

#include "core/TextUtils.hpp"
#include "platform/Utf8Win32.hpp"

#include <shellapi.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace pin_notes::ui {

namespace {

constexpr float kMinViewportWidthDip = 64.0f;
constexpr float kMaxViewportWidthDip = 32768.0f;
constexpr float kMinTextColumnWidthDip = 32.0f;
constexpr float kMaxLayoutHeightDip = 1.0e6f;

constexpr float kPagePaddingX = kNotePagePaddingXDip;
constexpr float kPagePaddingY = kNotePagePaddingYDip;
constexpr float kBlockGap = 5.0f;
constexpr float kListItemGap = 2.0f;
constexpr float kHeadingTopExtraGap = 5.0f;
constexpr float kHeadingRuleGap = 3.0f;
constexpr float kHeadingRuleHeight = 1.0f;

constexpr float kQuoteIndentPerLevel = 16.0f;
constexpr float kQuoteBarWidth = 3.0f;
constexpr float kQuotePadY = 4.0f;
constexpr float kQuotePadRight = 8.0f;
constexpr std::uint32_t kMaxVisualQuoteDepth = 8u;

constexpr float kListIndentPerLevel = 22.0f;
constexpr float kListMarkerMinWidth = 24.0f;
constexpr float kListMarkerTextGap = 6.0f;
constexpr float kCheckboxSizeDip = 14.0f;

constexpr float kCodeWellPadX = 10.0f;
constexpr float kCodeWellPadY = 8.0f;
constexpr float kInlineCodePadX = 1.5f;
constexpr float kInlineCodePadY = 0.5f;
constexpr float kHrHeightDip = 12.0f;

constexpr std::size_t kMaxHyperlinkLength = 32767u;

float sanitize_viewport_width(float raw_width) noexcept {
    if (!std::isfinite(raw_width) || raw_width < kMinViewportWidthDip) {
        return kMinViewportWidthDip;
    }
    if (raw_width > kMaxViewportWidthDip) {
        return kMaxViewportWidthDip;
    }
    return raw_width;
}

float finite_non_negative(float value) noexcept {
    return (std::isfinite(value) && value > 0.0f) ? value : 0.0f;
}

bool rect_contains(const core::RectDip& r, float x, float y) noexcept {
    return !r.empty() && x >= r.x && x < (r.x + r.width) && y >= r.y && y < (r.y + r.height);
}

char ascii_lower(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

bool starts_with_ascii_icase(std::string_view text, std::string_view prefix) noexcept {
    if (text.size() < prefix.size()) {
        return false;
    }
    for (std::size_t i = 0; i < prefix.size(); ++i) {
        if (ascii_lower(text[i]) != ascii_lower(prefix[i])) {
            return false;
        }
    }
    return true;
}

D2D1_RECT_F to_d2d_rect(const core::RectDip& r) noexcept {
    return D2D1::RectF(r.x, r.y, r.x + r.width, r.y + r.height);
}

struct InlineRangeRecord {
    DWRITE_TEXT_RANGE range{};
    core::InlineStyle style = core::InlineStyle::None;
    std::string_view href;
};

// Appends UTF-8 spans into UTF-16 text while tracking exact UTF-16 code-unit ranges
// so DWRITE_TEXT_RANGE aligns precisely even after multi-byte UTF-8 and surrogate-pair emojis.
struct BuiltInlineText {
    std::wstring wide_text;
    std::vector<InlineRangeRecord> ranges;
};

BuiltInlineText build_utf16_inline_text(const std::vector<core::InlineSpan>& inlines) {
    BuiltInlineText result{};
    result.ranges.reserve(inlines.size());

    constexpr std::size_t kMaxU32 = static_cast<std::size_t>(std::numeric_limits<UINT32>::max());
    for (const core::InlineSpan& span : inlines) {
        if (span.text.empty()) {
            continue;
        }
        std::wstring wide_part;
        if (auto converted = platform::utf8_to_wide(span.text); converted.has_value()) {
            wide_part = std::move(*converted);
        } else {
            wide_part = L"\uFFFD";
        }
        if (wide_part.empty()) {
            continue;
        }
        if (result.wide_text.size() >= kMaxU32 ||
            wide_part.size() > (kMaxU32 - result.wide_text.size())) {
            break;
        }

        const UINT32 start_pos = static_cast<UINT32>(result.wide_text.size());
        const UINT32 len = static_cast<UINT32>(wide_part.size());
        result.wide_text.append(wide_part);

        if (span.style != core::InlineStyle::None) {
            result.ranges.push_back(InlineRangeRecord{
                DWRITE_TEXT_RANGE{start_pos, len},
                span.style,
                std::string_view{span.href},
            });
        }
    }
    return result;
}

template <typename Callback>
void for_each_hit_test_rect(IDWriteTextLayout* text_layout,
                            DWRITE_TEXT_RANGE range,
                            float origin_x,
                            float origin_y,
                            Callback&& cb) {
    if (text_layout == nullptr || range.length == 0) {
        return;
    }

    std::array<DWRITE_HIT_TEST_METRICS, 8> stack_buf{};
    UINT32 actual_count = 0;
    HRESULT hr = text_layout->HitTestTextRange(
        range.startPosition, range.length, origin_x, origin_y, stack_buf.data(),
        static_cast<UINT32>(stack_buf.size()), &actual_count);

    if (SUCCEEDED(hr)) {
        const UINT32 count =
            std::min<UINT32>(actual_count, static_cast<UINT32>(stack_buf.size()));
        for (UINT32 i = 0; i < count; ++i) {
            const DWRITE_HIT_TEST_METRICS& m = stack_buf[i];
            if (std::isfinite(m.left) && std::isfinite(m.top) && std::isfinite(m.width) &&
                std::isfinite(m.height) && m.width > 0.0f && m.height > 0.0f) {
                cb(core::RectDip{m.left, m.top, m.width, m.height});
            }
        }
        return;
    }

    if (hr == HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER) && actual_count > 0) {
        std::vector<DWRITE_HIT_TEST_METRICS> heap_buf(actual_count);
        UINT32 second_count = 0;
        hr = text_layout->HitTestTextRange(
            range.startPosition, range.length, origin_x, origin_y, heap_buf.data(), actual_count,
            &second_count);
        if (SUCCEEDED(hr)) {
            const UINT32 count = std::min<UINT32>(second_count, actual_count);
            for (UINT32 i = 0; i < count; ++i) {
                const DWRITE_HIT_TEST_METRICS& m = heap_buf[i];
                if (std::isfinite(m.left) && std::isfinite(m.top) && std::isfinite(m.width) &&
                    std::isfinite(m.height) && m.width > 0.0f && m.height > 0.0f) {
                    cb(core::RectDip{m.left, m.top, m.width, m.height});
                }
            }
        }
    }
}

float measure_first_line_height(IDWriteTextLayout* text_layout, float fallback_height) {
    if (text_layout == nullptr) {
        return fallback_height;
    }
    std::array<DWRITE_LINE_METRICS, 8> stack_buf{};
    UINT32 actual_lines = 0;
    HRESULT hr = text_layout->GetLineMetrics(
        stack_buf.data(), static_cast<UINT32>(stack_buf.size()), &actual_lines);
    if (SUCCEEDED(hr) && actual_lines >= 1 && std::isfinite(stack_buf[0].height) &&
        stack_buf[0].height > 0.0f) {
        return stack_buf[0].height;
    }
    if (hr == HRESULT_FROM_WIN32(ERROR_INSUFFICIENT_BUFFER) && actual_lines > 0) {
        std::vector<DWRITE_LINE_METRICS> heap_buf(actual_lines);
        UINT32 second_count = 0;
        hr = text_layout->GetLineMetrics(heap_buf.data(), actual_lines, &second_count);
        if (SUCCEEDED(hr) && second_count >= 1 && std::isfinite(heap_buf[0].height) &&
            heap_buf[0].height > 0.0f) {
            return heap_buf[0].height;
        }
    }
    return fallback_height;
}

float measure_layout_height(IDWriteTextLayout* text_layout, float fallback_height) noexcept {
    if (text_layout == nullptr) {
        return fallback_height;
    }
    DWRITE_TEXT_METRICS metrics{};
    if (SUCCEEDED(text_layout->GetMetrics(&metrics)) && std::isfinite(metrics.height) &&
        metrics.height > 0.0f) {
        return metrics.height;
    }
    return fallback_height;
}

std::wstring unordered_bullet_for_depth(std::uint32_t list_depth) {
    switch (list_depth) {
        case 0:
            return L"\u2022";  // •
        case 1:
            return L"\u25E6";  // ◦
        default:
            return L"\u25AA";  // ▪
    }
}

platform::UniqueComPtr<ID2D1SolidColorBrush> create_brush(ID2D1RenderTarget* rt,
                                                          COLORREF color) noexcept {
    platform::UniqueComPtr<ID2D1SolidColorBrush> brush{};
    if (rt == nullptr) {
        return brush;
    }
    if (FAILED(rt->CreateSolidColorBrush(to_d2d_color(color), brush.put()))) {
        brush.reset();
    }
    return brush;
}

struct ClipTransformGuard {
    ID2D1RenderTarget* rt = nullptr;
    D2D1_MATRIX_3X2_F prev_transform{};
    bool active = false;

    ClipTransformGuard(ID2D1RenderTarget* target,
                       const D2D1_RECT_F& clip_rect,
                       float translate_x,
                       float translate_y) noexcept
        : rt(target) {
        if (rt == nullptr) {
            return;
        }
        rt->GetTransform(&prev_transform);
        rt->PushAxisAlignedClip(clip_rect, D2D1_ANTIALIAS_MODE_ALIASED);
        const D2D1_MATRIX_3X2_F next =
            D2D1::Matrix3x2F::Translation(translate_x, translate_y) * prev_transform;
        rt->SetTransform(next);
        active = true;
    }

    ~ClipTransformGuard() noexcept {
        if (active && rt != nullptr) {
            rt->SetTransform(prev_transform);
            rt->PopAxisAlignedClip();
        }
    }

    ClipTransformGuard(const ClipTransformGuard&) = delete;
    ClipTransformGuard& operator=(const ClipTransformGuard&) = delete;
};

struct LinkDrawingEffectGuard {
    IDWriteTextLayout* layout = nullptr;
    const std::vector<DWRITE_TEXT_RANGE>* ranges = nullptr;

    LinkDrawingEffectGuard(IDWriteTextLayout* text_layout,
                           const std::vector<DWRITE_TEXT_RANGE>& link_ranges,
                           ID2D1SolidColorBrush* link_brush) noexcept
        : layout(text_layout), ranges(&link_ranges) {
        if (layout == nullptr || link_brush == nullptr || ranges->empty()) {
            layout = nullptr;
            return;
        }
        for (const DWRITE_TEXT_RANGE& r : *ranges) {
            (void)layout->SetDrawingEffect(link_brush, r);
        }
    }

    ~LinkDrawingEffectGuard() noexcept {
        if (layout != nullptr && ranges != nullptr) {
            for (const DWRITE_TEXT_RANGE& r : *ranges) {
                (void)layout->SetDrawingEffect(nullptr, r);
            }
        }
    }

    LinkDrawingEffectGuard(const LinkDrawingEffectGuard&) = delete;
    LinkDrawingEffectGuard& operator=(const LinkDrawingEffectGuard&) = delete;
};

void draw_win98_checkbox(ID2D1RenderTarget* rt,
                         const core::RectDip& rc,
                         bool checked,
                         ID2D1SolidColorBrush* brush,
                         const ThemePalette& pal) noexcept {
    if (rt == nullptr || brush == nullptr || rc.empty()) {
        return;
    }

    const float x0 = rc.x;
    const float y0 = rc.y;
    const float x1 = rc.x + rc.width;
    const float y1 = rc.y + rc.height;

    brush->SetColor(to_d2d_color(pal.surface));
    rt->FillRectangle(D2D1::RectF(x0, y0, x1, y1), brush);

    // Authentic Win98 2px EDGE_SUNKEN bevel.
    brush->SetColor(to_d2d_color(pal.shadow));
    rt->FillRectangle(D2D1::RectF(x0, y0, x1, y0 + 1.0f), brush);
    rt->FillRectangle(D2D1::RectF(x0, y0, x0 + 1.0f, y1), brush);

    brush->SetColor(to_d2d_color(pal.highlight));
    rt->FillRectangle(D2D1::RectF(x0, y1 - 1.0f, x1, y1), brush);
    rt->FillRectangle(D2D1::RectF(x1 - 1.0f, y0, x1, y1), brush);

    if (rc.width >= 4.0f && rc.height >= 4.0f) {
        brush->SetColor(to_d2d_color(pal.dark_shadow));
        rt->FillRectangle(D2D1::RectF(x0 + 1.0f, y0 + 1.0f, x1 - 1.0f, y0 + 2.0f), brush);
        rt->FillRectangle(D2D1::RectF(x0 + 1.0f, y0 + 1.0f, x0 + 2.0f, y1 - 1.0f), brush);

        brush->SetColor(to_d2d_color(pal.chrome_face));
        rt->FillRectangle(D2D1::RectF(x0 + 1.0f, y1 - 2.0f, x1 - 1.0f, y1 - 1.0f), brush);
        rt->FillRectangle(D2D1::RectF(x1 - 2.0f, y0 + 1.0f, x1 - 1.0f, y1 - 1.0f), brush);
    }

    if (checked) {
        brush->SetColor(to_d2d_color(pal.checkbox_check));
        const D2D1_POINT_2F p0 = D2D1::Point2F(x0 + rc.width * 0.22f, y0 + rc.height * 0.52f);
        const D2D1_POINT_2F p1 = D2D1::Point2F(x0 + rc.width * 0.43f, y0 + rc.height * 0.74f);
        const D2D1_POINT_2F p2 = D2D1::Point2F(x0 + rc.width * 0.78f, y0 + rc.height * 0.28f);
        rt->DrawLine(p0, p1, brush, 2.0f);
        rt->DrawLine(p1, p2, brush, 2.0f);
    }
}

}  // namespace

platform::UniqueComPtr<ID2D1DCRenderTarget> create_dc_render_target(
    ID2D1Factory* d2d_factory) noexcept {
    if (d2d_factory == nullptr) {
        return {};
    }

    const D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE),
        96.0f,
        96.0f,
        D2D1_RENDER_TARGET_USAGE_NONE,
        D2D1_FEATURE_LEVEL_DEFAULT);

    platform::UniqueComPtr<ID2D1DCRenderTarget> target{};
    if (FAILED(d2d_factory->CreateDCRenderTarget(&props, target.put())) || !target) {
        return {};
    }
    target->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_CLEARTYPE);
    return target;
}

MarkdownRenderer::MarkdownRenderer(IDWriteFactory* dwrite_factory,
                                   const FontLoader* font_loader,
                                   const Theme* theme) noexcept
    : dwrite_factory_(dwrite_factory),
      font_loader_(font_loader),
      theme_(theme != nullptr ? theme : &default_win98_theme()) {}

ViewLayout MarkdownRenderer::build_layout(const core::ParsedDocument& doc,
                                          core::NoteFormat format,
                                          std::string_view bom_free_body,
                                          float viewport_width_dip) const {
    ViewLayout layout{};
    layout.format = format;
    layout.viewport_width_dip = sanitize_viewport_width(viewport_width_dip);

    if (dwrite_factory_ == nullptr || font_loader_ == nullptr || theme_ == nullptr) {
        return layout;
    }

    const float base_body_dip =
        std::max({kMinBaseBodyFontDip, theme_->typography.base_body_dip,
                  font_loader_->base_body_font_dip()});
    const float code_dip =
        std::max({kMinBaseBodyFontDip, theme_->typography.code_dip,
                  font_loader_->base_body_font_dip()});
    const float content_width =
        std::max(kMinTextColumnWidthDip, layout.viewport_width_dip - 2.0f * kPagePaddingX);

    // -------------------------------------------------------------------------
    // Plain Text (.txt): ignore doc completely, lay out verbatim in monospace.
    // -------------------------------------------------------------------------
    if (format == core::NoteFormat::PlainText) {
        if (bom_free_body.empty()) {
            return layout;
        }
        std::wstring wide_text;
        if (auto wide_opt = platform::utf8_to_wide(bom_free_body); wide_opt.has_value()) {
            wide_text = std::move(*wide_opt);
        } else {
            wide_text = L"\uFFFD";
        }
        if (wide_text.empty() ||
            wide_text.size() > static_cast<std::size_t>(std::numeric_limits<UINT32>::max())) {
            return layout;
        }

        auto mono_fmt = font_loader_->create_text_format(
            dwrite_factory_, true, code_dip, DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_FONT_STYLE_NORMAL);
        if (!mono_fmt) {
            return layout;
        }
        (void)mono_fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_EMERGENCY_BREAK);

        platform::UniqueComPtr<IDWriteTextLayout> text_layout{};
        const HRESULT hr = dwrite_factory_->CreateTextLayout(
            wide_text.c_str(), static_cast<UINT32>(wide_text.size()), mono_fmt.get(),
            content_width, kMaxLayoutHeightDip, text_layout.put());
        if (FAILED(hr) || !text_layout) {
            return layout;
        }

        const float text_h = measure_layout_height(text_layout.get(), code_dip * 1.3f);
        LaidOutBlock blk{};
        blk.kind = core::BlockKind::Paragraph;
        blk.is_plain_text = true;
        blk.text_origin_x = kPagePaddingX;
        blk.text_origin_y = kPagePaddingY;
        blk.bounds = core::RectDip{kPagePaddingX, kPagePaddingY, content_width, text_h};
        blk.text_layout = std::move(text_layout);

        layout.blocks.push_back(std::move(blk));
        layout.content_height_dip = kPagePaddingY * 2.0f + text_h;
        return layout;
    }

    // -------------------------------------------------------------------------
    // Markdown (.md): full v1 CommonMark + GFM subset.
    // -------------------------------------------------------------------------
    if (doc.blocks.empty()) {
        return layout;
    }

    auto body_fmt = font_loader_->create_text_format(
        dwrite_factory_, false, base_body_dip, DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_FONT_STYLE_NORMAL);
    if (!body_fmt) {
        return layout;
    }
    (void)body_fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_EMERGENCY_BREAK);

    platform::UniqueComPtr<IDWriteTextFormat> mono_fmt{};
    platform::UniqueComPtr<IDWriteFontCollection> mono_collection{};
    bool mono_collection_queried = false;
    auto ensure_mono_fmt = [&]() -> IDWriteTextFormat* {
        if (!mono_fmt) {
            mono_fmt = font_loader_->create_text_format(
                dwrite_factory_, true, code_dip, DWRITE_FONT_WEIGHT_MEDIUM,
                DWRITE_FONT_STYLE_NORMAL);
            if (mono_fmt) {
                (void)mono_fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_EMERGENCY_BREAK);
            }
        }
        return mono_fmt.get();
    };
    auto ensure_mono_collection = [&]() -> IDWriteFontCollection* {
        if (!mono_collection_queried) {
            mono_collection_queried = true;
            if (IDWriteTextFormat* fmt = ensure_mono_fmt(); fmt != nullptr) {
                (void)fmt->GetFontCollection(mono_collection.put());
            }
        }
        return mono_collection.get();
    };

    std::array<platform::UniqueComPtr<IDWriteTextFormat>, 6> heading_fmts{};
    auto ensure_heading_fmt = [&](int level) -> IDWriteTextFormat* {
        const int clamped = std::clamp<int>(level, 1, 6);
        auto& slot = heading_fmts[static_cast<std::size_t>(clamped - 1)];
        if (!slot) {
            const float h_size = std::max(base_body_dip, theme_->typography.heading_dip(clamped));
            slot = font_loader_->create_text_format(
                dwrite_factory_, false, h_size, DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL);
            if (slot) {
                (void)slot->SetWordWrapping(DWRITE_WORD_WRAPPING_EMERGENCY_BREAK);
            }
        }
        return slot ? slot.get() : body_fmt.get();
    };

    const std::wstring mono_family_name(font_loader_->mono_family_name());

    layout.blocks.reserve(doc.blocks.size());

    float cursor_y = kPagePaddingY;
    const float right_edge = kPagePaddingX + content_width;

    for (std::size_t idx = 0; idx < doc.blocks.size(); ++idx) {
        const core::RenderBlock& src = doc.blocks[idx];

        if (idx > 0) {
            const core::RenderBlock& prev = doc.blocks[idx - 1];
            const bool consecutive_list_items =
                prev.kind == core::BlockKind::ListItem && src.kind == core::BlockKind::ListItem;
            cursor_y += consecutive_list_items ? kListItemGap : kBlockGap;
            if (src.kind == core::BlockKind::Heading) {
                cursor_y += kHeadingTopExtraGap;
            }
        }

        LaidOutBlock out{};
        out.kind = src.kind;
        out.source_block_index = idx;
        out.heading_level = src.heading_level;
        out.quote_depth = std::min<std::uint32_t>(src.quote_depth, kMaxVisualQuoteDepth);
        out.list_depth = src.list_depth;
        out.enclosing_list_count = src.enclosing_list_count;
        out.list_ordered = src.list_ordered;
        out.list_number = src.list_number;
        out.is_task = src.is_task;
        out.task_checked = src.task_checked;

        // Compute horizontal indentation (enclosing lists + quote nesting) clamped safely.
        const float max_indent = std::max(0.0f, content_width - kMinTextColumnWidthDip);
        float list_indent = 0.0f;
        if (src.kind == core::BlockKind::ListItem) {
            list_indent = static_cast<float>(std::min<std::uint32_t>(src.list_depth, 16u)) *
                          kListIndentPerLevel;
        } else if (src.enclosing_list_count > 0) {
            const std::uint32_t capped = std::min<std::uint32_t>(src.enclosing_list_count, 16u);
            list_indent = static_cast<float>(capped - 1u) * kListIndentPerLevel +
                          kListMarkerMinWidth;
        }
        const float clamped_list_indent = std::min(list_indent, max_indent);
        const float remaining_for_quotes = std::max(0.0f, max_indent - clamped_list_indent);
        const std::uint32_t max_fitting_quotes =
            static_cast<std::uint32_t>(remaining_for_quotes / kQuoteIndentPerLevel);
        out.quote_depth = std::min({src.quote_depth, kMaxVisualQuoteDepth, max_fitting_quotes});
        const float quote_indent =
            static_cast<float>(out.quote_depth) * kQuoteIndentPerLevel;
        const float total_indent = std::min(clamped_list_indent + quote_indent, max_indent);

        out.quote_bar_start_x = kPagePaddingX + clamped_list_indent;
        const float block_x = kPagePaddingX + total_indent;
        const float quote_right_pad = (out.quote_depth > 0) ? kQuotePadRight : 0.0f;
        const float avail_width =
            std::max(kMinTextColumnWidthDip, right_edge - block_x - quote_right_pad);
        const float quote_pad_y = (out.quote_depth > 0) ? kQuotePadY : 0.0f;

        if (src.kind == core::BlockKind::HorizontalRule) {
            const float block_top = cursor_y;
            const float block_h = kHrHeightDip + 2.0f * quote_pad_y;
            out.rule_rect = core::RectDip{
                block_x, block_top + block_h * 0.5f - 1.0f, avail_width, 2.0f};
            out.bounds = core::RectDip{
                (out.quote_depth > 0) ? out.quote_bar_start_x : block_x,
                block_top,
                right_edge - ((out.quote_depth > 0) ? out.quote_bar_start_x : block_x),
                block_h};
            cursor_y = block_top + block_h;
            layout.blocks.push_back(std::move(out));
            continue;
        }

        if (src.kind == core::BlockKind::CodeBlock) {
            std::string_view code_view(src.code_text);
            if (code_view.ends_with("\r\n")) {
                code_view.remove_suffix(2);
            } else if (code_view.ends_with('\n')) {
                code_view.remove_suffix(1);
            }

            std::wstring wide_code;
            if (!code_view.empty()) {
                if (auto converted = platform::utf8_to_wide(code_view); converted.has_value()) {
                    wide_code = std::move(*converted);
                } else {
                    wide_code = L"\uFFFD";
                }
            }

            const float pad_x =
                std::min(kCodeWellPadX, std::max(0.0f, (avail_width - 1.0f) * 0.5f));
            const float inner_width = std::max(1.0f, avail_width - 2.0f * pad_x);
            const float min_line_h = code_dip * 1.3f;
            float text_h = min_line_h;

            if (!wide_code.empty() &&
                wide_code.size() <= static_cast<std::size_t>(std::numeric_limits<UINT32>::max())) {
                if (IDWriteTextFormat* code_fmt = ensure_mono_fmt(); code_fmt != nullptr) {
                    platform::UniqueComPtr<IDWriteTextLayout> code_layout{};
                    const HRESULT hr = dwrite_factory_->CreateTextLayout(
                        wide_code.c_str(), static_cast<UINT32>(wide_code.size()), code_fmt,
                        inner_width, kMaxLayoutHeightDip, code_layout.put());
                    if (SUCCEEDED(hr) && code_layout) {
                        text_h = std::max(
                            min_line_h, measure_layout_height(code_layout.get(), min_line_h));
                        out.text_layout = std::move(code_layout);
                    }
                }
            }

            const float block_top = cursor_y;
            const float well_y = block_top + quote_pad_y;
            const float well_h = text_h + 2.0f * kCodeWellPadY;
            out.well_rect = core::RectDip{block_x, well_y, avail_width, well_h};
            out.text_origin_x = block_x + pad_x;
            out.text_origin_y = well_y + kCodeWellPadY;

            const float total_h = well_h + 2.0f * quote_pad_y;
            const float bounds_x = (out.quote_depth > 0) ? out.quote_bar_start_x : block_x;
            out.bounds = core::RectDip{bounds_x, block_top, right_edge - bounds_x, total_h};
            cursor_y = block_top + total_h;
            layout.blocks.push_back(std::move(out));
            continue;
        }

        // Heading, Paragraph, or ListItem: inline-styled DirectWrite text layout.
        IDWriteTextFormat* base_fmt = body_fmt.get();
        float inline_code_size = code_dip;
        if (src.kind == core::BlockKind::Heading) {
            const int lvl = std::clamp<int>(src.heading_level, 1, 6);
            base_fmt = ensure_heading_fmt(lvl);
            const float h_size = std::max(base_body_dip, theme_->typography.heading_dip(lvl));
            inline_code_size = std::max(code_dip, h_size * 0.92f);
        }

        float text_x = block_x;
        float text_width = avail_width;
        float marker_col_width = 0.0f;

        if (src.kind == core::BlockKind::ListItem) {
            marker_col_width = kListMarkerMinWidth;
            if (!src.is_task) {
                const std::wstring marker_text =
                    src.list_ordered ? (std::to_wstring(src.list_number) + L".")
                                     : unordered_bullet_for_depth(src.list_depth);
                platform::UniqueComPtr<IDWriteTextLayout> m_layout{};
                if (SUCCEEDED(dwrite_factory_->CreateTextLayout(
                        marker_text.c_str(), static_cast<UINT32>(marker_text.size()),
                        body_fmt.get(), avail_width, kMaxLayoutHeightDip, m_layout.put())) &&
                    m_layout) {
                    DWRITE_TEXT_METRICS m_metrics{};
                    if (SUCCEEDED(m_layout->GetMetrics(&m_metrics)) &&
                        std::isfinite(m_metrics.widthIncludingTrailingWhitespace)) {
                        marker_col_width = std::max(
                            kListMarkerMinWidth,
                            m_metrics.widthIncludingTrailingWhitespace + kListMarkerTextGap);
                    }
                    out.marker_layout = std::move(m_layout);
                }
            }
            const float hard_cap = std::max(0.0f, avail_width - 1.0f);
            float max_marker_col = std::max(0.0f, avail_width - kMinTextColumnWidthDip);
            if (src.is_task) {
                const float min_task_marker = 2.0f + kCheckboxSizeDip + 2.0f;
                max_marker_col = std::min(std::max(max_marker_col, min_task_marker), hard_cap);
            } else {
                const float min_non_task_marker = std::min(marker_col_width, avail_width * 0.5f);
                max_marker_col = std::min(std::max(max_marker_col, min_non_task_marker), hard_cap);
            }
            marker_col_width = std::min(marker_col_width, max_marker_col);
            if (out.marker_layout) {
                const float marker_max_w = std::max(1.0f, marker_col_width - 2.0f);
                (void)out.marker_layout->SetMaxWidth(marker_max_w);
            }
            text_x = block_x + marker_col_width;
            text_width = std::max(1.0f, avail_width - marker_col_width);
        }

        const float block_top = cursor_y;
        const float text_y = block_top + quote_pad_y;
        out.text_origin_x = text_x;
        out.text_origin_y = text_y;
        out.marker_origin_x = block_x + 2.0f;
        out.marker_origin_y = text_y;

        const BuiltInlineText built = build_utf16_inline_text(src.inlines);
        const float default_line_h =
            (src.kind == core::BlockKind::Heading)
                ? std::max(base_body_dip, theme_->typography.heading_dip(src.heading_level)) * 1.25f
                : base_body_dip * 1.3f;
        float text_h = default_line_h;

        if (!built.wide_text.empty()) {
            platform::UniqueComPtr<IDWriteTextLayout> text_layout{};
            const HRESULT hr = dwrite_factory_->CreateTextLayout(
                built.wide_text.c_str(), static_cast<UINT32>(built.wide_text.size()), base_fmt,
                text_width, kMaxLayoutHeightDip, text_layout.put());
            if (SUCCEEDED(hr) && text_layout) {
                // Apply inline formatting spans using exact UTF-16 DWRITE_TEXT_RANGE.
                for (const InlineRangeRecord& rec : built.ranges) {
                    if (core::has_style(rec.style, core::InlineStyle::Bold)) {
                        (void)text_layout->SetFontWeight(DWRITE_FONT_WEIGHT_BOLD, rec.range);
                    }
                    if (core::has_style(rec.style, core::InlineStyle::Italic)) {
                        (void)text_layout->SetFontStyle(DWRITE_FONT_STYLE_ITALIC, rec.range);
                    }
                    if (core::has_style(rec.style, core::InlineStyle::Strikethrough)) {
                        (void)text_layout->SetStrikethrough(TRUE, rec.range);
                    }
                    if (core::has_style(rec.style, core::InlineStyle::Code)) {
                        if (IDWriteFontCollection* mc = ensure_mono_collection(); mc != nullptr) {
                            (void)text_layout->SetFontCollection(mc, rec.range);
                        }
                        (void)text_layout->SetFontFamilyName(mono_family_name.c_str(), rec.range);
                        (void)text_layout->SetFontSize(inline_code_size, rec.range);
                    }
                    if (core::has_style(rec.style, core::InlineStyle::Link) && !rec.href.empty()) {
                        (void)text_layout->SetUnderline(TRUE, rec.range);
                        out.link_ranges.push_back(rec.range);
                    }
                }

                // Compute hit-test boxes AFTER all font/size formatting spans are applied
                // so metrics reflect the final shaped glyphs and line wrapping.
                for (const InlineRangeRecord& rec : built.ranges) {
                    if (core::has_style(rec.style, core::InlineStyle::Code)) {
                        for_each_hit_test_rect(
                            text_layout.get(), rec.range, text_x, text_y,
                            [&](const core::RectDip& r) {
                                out.inline_code_rects.push_back(core::RectDip{
                                    std::max(0.0f, r.x - kInlineCodePadX),
                                    std::max(0.0f, r.y - kInlineCodePadY),
                                    r.width + 2.0f * kInlineCodePadX,
                                    r.height + 2.0f * kInlineCodePadY});
                            });
                    }
                    if (core::has_style(rec.style, core::InlineStyle::Link) && !rec.href.empty()) {
                        for_each_hit_test_rect(
                            text_layout.get(), rec.range, text_x, text_y,
                            [&](const core::RectDip& r) {
                                layout.link_targets.push_back(
                                    LinkHitTarget{r, std::string(rec.href)});
                            });
                    }
                }

                text_h = measure_layout_height(text_layout.get(), default_line_h);
                out.text_layout = std::move(text_layout);
            }
        }

        if (out.marker_layout) {
            text_h = std::max(text_h, measure_layout_height(out.marker_layout.get(), 0.0f));
        }

        if (src.kind == core::BlockKind::ListItem && src.is_task) {
            const float first_line_h =
                measure_first_line_height(out.text_layout.get(), default_line_h);
            const float cb_y = text_y + std::max(0.0f, (first_line_h - kCheckboxSizeDip) * 0.5f);
            out.checkbox_rect = core::RectDip{block_x + 2.0f, cb_y, kCheckboxSizeDip, kCheckboxSizeDip};
            layout.checkbox_targets.push_back(
                CheckboxHitTarget{out.checkbox_rect, src.task_mark_offset, src.task_checked});
            text_h = std::max(text_h, (cb_y + kCheckboxSizeDip) - text_y);
        }

        float extra_bottom = 0.0f;
        if (src.kind == core::BlockKind::Heading && src.heading_level >= 1 &&
            src.heading_level <= 2) {
            out.rule_rect = core::RectDip{
                block_x, text_y + text_h + kHeadingRuleGap, avail_width, kHeadingRuleHeight};
            extra_bottom = kHeadingRuleGap + kHeadingRuleHeight;
        }

        const float total_h = text_h + extra_bottom + 2.0f * quote_pad_y;
        const float bounds_x = (out.quote_depth > 0) ? out.quote_bar_start_x : block_x;
        out.bounds = core::RectDip{bounds_x, block_top, right_edge - bounds_x, total_h};
        cursor_y = block_top + total_h;
        layout.blocks.push_back(std::move(out));
    }

    layout.content_height_dip = finite_non_negative(cursor_y + kPagePaddingY);

    // Align heading_y_offsets 1:1 with doc.headings via each heading's block_index.
    layout.heading_y_offsets.reserve(doc.headings.size());
    for (const core::ChapterHeading& heading : doc.headings) {
        if (heading.block_index < layout.blocks.size()) {
            layout.heading_y_offsets.push_back(
                finite_non_negative(layout.blocks[heading.block_index].bounds.y));
        } else {
            layout.heading_y_offsets.push_back(layout.content_height_dip);
        }
    }

    return layout;
}

// Single-threaded UI/Direct2D render pass (LinkDrawingEffectGuard temporarily attaches link_brush).
void MarkdownRenderer::render(ID2D1RenderTarget* rt,
                              const ViewLayout& layout,
                              const core::RectDip& viewport_dip,
                              float scroll_y_dip) const {
    if (rt == nullptr || theme_ == nullptr || viewport_dip.empty()) {
        return;
    }
    if (!std::isfinite(viewport_dip.x) || !std::isfinite(viewport_dip.y) ||
        !std::isfinite(viewport_dip.width) || !std::isfinite(viewport_dip.height)) {
        return;
    }

    const float safe_scroll_y = std::isfinite(scroll_y_dip) ? scroll_y_dip : 0.0f;
    const ThemePalette& pal = theme_->palette;

    auto brush = create_brush(rt, pal.surface);
    if (!brush) {
        return;
    }

    const D2D1_RECT_F vp_rect = to_d2d_rect(viewport_dip);
    rt->FillRectangle(vp_rect, brush.get());

    if (layout.blocks.empty()) {
        return;
    }

    const float visible_top = safe_scroll_y;
    const float visible_bottom = safe_scroll_y + viewport_dip.height;

    const auto first_visible = std::lower_bound(
        layout.blocks.begin(), layout.blocks.end(), visible_top,
        [](const LaidOutBlock& b, float top) noexcept {
            return (b.bounds.y + b.bounds.height) < top;
        });
    if (first_visible == layout.blocks.end() || first_visible->bounds.y > visible_bottom) {
        return;
    }

    ClipTransformGuard clip_guard(rt, vp_rect, viewport_dip.x, viewport_dip.y - safe_scroll_y);
    platform::UniqueComPtr<ID2D1SolidColorBrush> link_brush{};

    for (auto it = first_visible; it != layout.blocks.end(); ++it) {
        const LaidOutBlock& block = *it;
        const float block_top = block.bounds.y;
        if (block_top > visible_bottom) {
            break;
        }
        const float block_bottom = block_top + block.bounds.height;
        if (block_bottom < visible_top) {
            continue;
        }

        // 1. Blockquote fill & depth accent stripes.
        if (block.quote_depth > 0) {
            brush->SetColor(to_d2d_color(pal.blockquote_bg));
            rt->FillRectangle(to_d2d_rect(block.bounds), brush.get());

            brush->SetColor(to_d2d_color(pal.blockquote_bar));
            for (std::uint32_t d = 0; d < block.quote_depth; ++d) {
                const float bar_x =
                    block.quote_bar_start_x + static_cast<float>(d) * kQuoteIndentPerLevel;
                rt->FillRectangle(
                    D2D1::RectF(bar_x, block_top, bar_x + kQuoteBarWidth, block_bottom),
                    brush.get());
            }
        }

        // 2. Fenced/indented code well box.
        if (block.kind == core::BlockKind::CodeBlock && !block.well_rect.empty()) {
            const D2D1_RECT_F well = to_d2d_rect(block.well_rect);
            brush->SetColor(to_d2d_color(pal.code_well_bg));
            rt->FillRectangle(well, brush.get());

            brush->SetColor(to_d2d_color(pal.code_well_border));
            const D2D1_RECT_F stroke = D2D1::RectF(
                well.left + 0.5f, well.top + 0.5f, well.right - 0.5f, well.bottom - 0.5f);
            rt->DrawRectangle(stroke, brush.get(), 1.0f);
        }

        // 3. Inline code highlights (behind text layout).
        if (!block.inline_code_rects.empty()) {
            for (const core::RectDip& r : block.inline_code_rects) {
                if (r.empty()) {
                    continue;
                }
                const D2D1_RECT_F dr = to_d2d_rect(r);
                brush->SetColor(to_d2d_color(pal.code_well_bg));
                rt->FillRectangle(dr, brush.get());
                brush->SetColor(to_d2d_color(pal.code_well_border));
                rt->DrawRectangle(dr, brush.get(), 0.75f);
            }
        }

        // 4. HorizontalRule or Heading H1/H2 divider.
        if (block.kind == core::BlockKind::HorizontalRule && !block.rule_rect.empty()) {
            const float x0 = block.rule_rect.x;
            const float x1 = block.rule_rect.x + block.rule_rect.width;
            const float y0 = block.rule_rect.y;
            brush->SetColor(to_d2d_color(pal.rule_line));
            rt->FillRectangle(D2D1::RectF(x0, y0, x1, y0 + 1.0f), brush.get());
            brush->SetColor(to_d2d_color(pal.chrome_face));
            rt->FillRectangle(D2D1::RectF(x0, y0 + 1.0f, x1, y0 + 2.0f), brush.get());
        } else if (block.kind == core::BlockKind::Heading && !block.rule_rect.empty()) {
            brush->SetColor(to_d2d_color(pal.code_well_border));
            rt->FillRectangle(to_d2d_rect(block.rule_rect), brush.get());
        }

        // 5. List item marker (Win98 3D checkbox, bullet, or ordinal).
        if (block.kind == core::BlockKind::ListItem) {
            if (block.is_task) {
                draw_win98_checkbox(rt, block.checkbox_rect, block.task_checked, brush.get(), pal);
            } else if (block.marker_layout) {
                brush->SetColor(to_d2d_color(pal.text_primary));
                rt->DrawTextLayout(
                    D2D1::Point2F(block.marker_origin_x, block.marker_origin_y),
                    block.marker_layout.get(), brush.get(), D2D1_DRAW_TEXT_OPTIONS_NONE);
            }
        }

        // 6. Main block text layout (with temporary link drawing-effect brush restored on exit).
        if (block.text_layout) {
            if (!block.link_ranges.empty() && !link_brush) {
                link_brush = create_brush(rt, pal.hyperlink);
            }
            brush->SetColor(to_d2d_color(pal.text_primary));
            LinkDrawingEffectGuard link_guard(
                block.text_layout.get(), block.link_ranges, link_brush.get());
            rt->DrawTextLayout(
                D2D1::Point2F(block.text_origin_x, block.text_origin_y),
                block.text_layout.get(), brush.get(), D2D1_DRAW_TEXT_OPTIONS_NONE);
        }
    }
}

std::optional<std::size_t> hit_test_checkbox(const ViewLayout& layout,
                                             float x_dip,
                                             float y_dip,
                                             float scroll_y_dip) noexcept {
    if (!std::isfinite(x_dip) || !std::isfinite(y_dip) || !std::isfinite(scroll_y_dip)) {
        return std::nullopt;
    }
    const float doc_y = y_dip + scroll_y_dip;
    if (!std::isfinite(doc_y)) {
        return std::nullopt;
    }
    for (const CheckboxHitTarget& target : layout.checkbox_targets) {
        if (rect_contains(target.rect, x_dip, doc_y)) {
            return target.mark_offset;
        }
    }
    return std::nullopt;
}

std::optional<std::string_view> hit_test_link(const ViewLayout& layout,
                                              float x_dip,
                                              float y_dip,
                                              float scroll_y_dip) noexcept {
    if (!std::isfinite(x_dip) || !std::isfinite(y_dip) || !std::isfinite(scroll_y_dip)) {
        return std::nullopt;
    }
    const float doc_y = y_dip + scroll_y_dip;
    if (!std::isfinite(doc_y)) {
        return std::nullopt;
    }
    for (const LinkHitTarget& target : layout.link_targets) {
        if (rect_contains(target.rect, x_dip, doc_y)) {
            return std::string_view{target.href};
        }
    }
    return std::nullopt;
}

std::optional<float> heading_scroll_y(const ViewLayout& layout,
                                      std::size_t heading_index) noexcept {
    if (heading_index >= layout.heading_y_offsets.size()) {
        return std::nullopt;
    }
    return finite_non_negative(layout.heading_y_offsets[heading_index]);
}

bool is_safe_hyperlink_url(std::string_view href) noexcept {
    if (href.empty() || href.size() > kMaxHyperlinkLength) {
        return false;
    }
    if (href.front() == ' ' || href.back() == ' ') {
        return false;
    }
    for (char ch : href) {
        const unsigned char u = static_cast<unsigned char>(ch);
        if (u < 0x20u || u == 0x7Fu) {
            return false;
        }
    }
    if (!core::is_valid_utf8(href)) {
        return false;
    }

    if (starts_with_ascii_icase(href, "http://") || starts_with_ascii_icase(href, "https://")) {
        const std::size_t prefix_len = starts_with_ascii_icase(href, "https://") ? 8u : 7u;
        const std::string_view rest = href.substr(prefix_len);
        if (rest.empty() || rest.front() == ' ' || rest.front() == '/' || rest.front() == '\\') {
            return false;
        }
        if (rest.find(' ') != std::string_view::npos) {
            return false;
        }
        return true;
    }

    if (starts_with_ascii_icase(href, "mailto:")) {
        const std::string_view rest = href.substr(7u);
        if (rest.empty() || rest.front() == ' ') {
            return false;
        }
        for (char c : rest) {
            if (c != ' ') {
                return true;
            }
        }
        return false;
    }

    return false;
}

bool open_hyperlink(std::string_view href) noexcept {
    if (!is_safe_hyperlink_url(href)) {
        return false;
    }
    const auto wide = platform::utf8_to_wide(href);
    if (!wide || wide->empty()) {
        return false;
    }
    const HINSTANCE result =
        ::ShellExecuteW(nullptr, L"open", wide->c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    return reinterpret_cast<std::intptr_t>(result) > 32;
}

}  // namespace pin_notes::ui
