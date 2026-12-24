#pragma once

#include "core/LayoutModel.hpp"
#include "core/MarkdownParser.hpp"
#include "core/NoteTypes.hpp"
#include "platform/Win32Handles.hpp"
#include "ui/FontLoader.hpp"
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

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pin_notes::ui {

// Creates a Direct2D DC render target configured for 32bpp BGRA (alpha ignored) and ClearType
// text rendering, shared by on-screen back_dc_ windows and offscreen DIB smoke tests.
platform::UniqueComPtr<ID2D1DCRenderTarget> create_dc_render_target(
    ID2D1Factory* d2d_factory) noexcept;

struct CheckboxHitTarget {
    core::RectDip rect{};
    std::size_t mark_offset = 0;
    bool checked = false;

    constexpr bool operator==(const CheckboxHitTarget&) const noexcept = default;
};

struct LinkHitTarget {
    core::RectDip rect{};
    std::string href;

    bool operator==(const LinkHitTarget&) const = default;
};

struct CodeCopyHitTarget {
    core::RectDip rect{};
    std::size_t block_index = 0;

    constexpr bool operator==(const CodeCopyHitTarget&) const noexcept = default;
};

struct LaidOutBlock {
    core::BlockKind kind = core::BlockKind::Paragraph;
    std::size_t source_block_index = 0;
    std::uint8_t heading_level = 0;
    std::uint32_t quote_depth = 0;
    std::uint32_t list_depth = 0;
    std::uint32_t enclosing_list_count = 0;
    bool list_ordered = false;
    std::uint32_t list_number = 0;
    bool is_task = false;
    bool task_checked = false;
    bool is_plain_text = false;
    bool dimmed = false;

    core::RectDip bounds{};
    core::RectDip well_rect{};
    core::RectDip code_header_rect{};
    core::RectDip copy_btn_rect{};
    core::RectDip checkbox_rect{};
    core::RectDip rule_rect{};
    float text_origin_x = 0.0f;
    float text_origin_y = 0.0f;
    float marker_origin_x = 0.0f;
    float marker_origin_y = 0.0f;
    float quote_bar_start_x = 0.0f;

    platform::UniqueComPtr<IDWriteTextLayout> text_layout{};
    platform::UniqueComPtr<IDWriteTextLayout> marker_layout{};
    platform::UniqueComPtr<IDWriteTextLayout> code_lang_layout{};
    std::vector<DWRITE_TEXT_RANGE> link_ranges;
    std::vector<core::RectDip> inline_code_rects;
};

// Move-only cached layout for View Mode rendering, hit-testing, and chapter jump navigation.
// Independent of any ID2D1RenderTarget so it survives device loss and offscreen/on-screen switches.
struct ViewLayout {
    ViewLayout() noexcept = default;
    ~ViewLayout() noexcept = default;

    ViewLayout(const ViewLayout&) = delete;
    ViewLayout& operator=(const ViewLayout&) = delete;

    ViewLayout(ViewLayout&&) noexcept = default;
    ViewLayout& operator=(ViewLayout&&) noexcept = default;

    core::NoteFormat format = core::NoteFormat::Markdown;
    float viewport_width_dip = 0.0f;
    float content_height_dip = 0.0f;
    std::vector<LaidOutBlock> blocks;
    std::vector<CheckboxHitTarget> checkbox_targets;
    std::vector<LinkHitTarget> link_targets;
    std::vector<CodeCopyHitTarget> code_copy_targets;
    std::vector<float> heading_y_offsets;
    platform::UniqueComPtr<IDWriteTextLayout> copy_label_layout{};
    platform::UniqueComPtr<IDWriteTextLayout> copied_label_layout{};
};

// Pure Direct2D + DirectWrite View Mode layout & renderer for .md and plain .txt notes.
// Never creates an HWND or DXGI swapchain; borrows non-owning factory, font loader, and theme.
class MarkdownRenderer {
public:
    MarkdownRenderer(IDWriteFactory* dwrite_factory,
                     const FontLoader* font_loader,
                     const Theme* theme = &default_win98_theme()) noexcept;

    ViewLayout build_layout(const core::ParsedDocument& doc,
                            core::NoteFormat format,
                            std::string_view bom_free_body,
                            float viewport_width_dip) const;

    void render(ID2D1RenderTarget* rt,
                const ViewLayout& layout,
                const core::RectDip& viewport_dip,
                float scroll_y_dip,
                std::optional<std::size_t> copied_block_index = std::nullopt) const;

private:
    IDWriteFactory* dwrite_factory_ = nullptr;
    const FontLoader* font_loader_ = nullptr;
    const Theme* theme_ = &default_win98_theme();
};

// Hit-tests View Mode task checkboxes in viewport-local DIPs with scroll offset.
// Returns the exact UTF-8 byte offset of the task marker when hit, else std::nullopt.
std::optional<std::size_t> hit_test_checkbox(const ViewLayout& layout,
                                             float x_dip,
                                             float y_dip,
                                             float scroll_y_dip) noexcept;

// Hit-tests View Mode hyperlinks in viewport-local DIPs with scroll offset.
// Returns a non-owning view of the target URL backed by layout.link_targets when hit.
std::optional<std::string_view> hit_test_link(const ViewLayout& layout,
                                              float x_dip,
                                              float y_dip,
                                              float scroll_y_dip) noexcept;

// Hit-tests View Mode fenced code block "Copy" buttons in viewport-local DIPs with scroll offset.
// Returns the source ParsedDocument block index when hit, else std::nullopt.
std::optional<std::size_t> hit_test_code_copy(const ViewLayout& layout,
                                              float x_dip,
                                              float y_dip,
                                              float scroll_y_dip) noexcept;

// Returns the clamped non-negative Y scroll offset in DIPs for doc.headings[heading_index].
std::optional<float> heading_scroll_y(const ViewLayout& layout,
                                      std::size_t heading_index) noexcept;

// Strictly allowlists case-insensitive http://, https://, and mailto: URLs with no embedded NUL
// or ASCII control chars (< 0x20 or 0x7F), rejecting dangerous schemes, UNC paths, and blanks.
bool is_safe_hyperlink_url(std::string_view href) noexcept;

// Validates href with is_safe_hyperlink_url and opens it via ShellExecuteW(L"open").
bool open_hyperlink(std::string_view href) noexcept;

}  // namespace pin_notes::ui
