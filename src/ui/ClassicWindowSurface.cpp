#include "ui/ClassicWindowSurface.hpp"

#include "platform/FileWatcher.hpp"
#include "resource.h"
#include "ui/MarkdownRenderer.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <utility>

namespace pin_notes::ui {

namespace {

template <typename HandleT>
void replace_if_valid(platform::UniqueGdiObject<HandleT>& slot, HandleT raw_handle) noexcept {
    if (raw_handle != nullptr) {
        slot.reset(raw_handle);
    }
}

}  // namespace

std::wstring_view format_watcher_warning(const platform::FileWatcherStatus& status) noexcept {
    if (status.skipped_over_cap_dirs > 0) {
        return kDefaultWatcherCapWarningText;
    }
    if (status.failed_dirs > 0) {
        return kDefaultWatcherOfflineWarningText;
    }
    return {};
}

ClassicWindowSurface::~ClassicWindowSurface() noexcept {
    release_all_render_resources();
}

GdiFontUpdate ClassicWindowSurface::apply_rebuilt_fonts(
    platform::UniqueGdiObject<HFONT> new_ui,
    platform::UniqueGdiObject<HFONT> new_bold) noexcept {
    GdiFontUpdate update{};
    if (new_ui) {
        update.retired_font_ui = std::move(font_ui_);
        font_ui_ = std::move(new_ui);
        update.font_ui_updated = true;
    }
    if (new_bold) {
        font_ui_bold_ = std::move(new_bold);
        update.font_ui_bold_updated = true;
    }
    return update;
}

GdiFontUpdate ClassicWindowSurface::rebuild_gdi_resources(const Theme& theme,
                                                          const FontLoader& font_loader,
                                                          float dpi_scale) noexcept {
    const float scale = (std::isfinite(dpi_scale) && dpi_scale > 0.0f) ? dpi_scale : 1.0f;
    const ThemePalette& pal = theme.palette;

    replace_if_valid(brush_chrome_, ::CreateSolidBrush(pal.chrome_face));
    replace_if_valid(brush_surface_, ::CreateSolidBrush(pal.surface));
    replace_if_valid(brush_list_bg_, ::CreateSolidBrush(pal.list_bg));
    replace_if_valid(brush_sel_bg_, ::CreateSolidBrush(pal.selection_bg));
    replace_if_valid(pen_hi_, ::CreatePen(PS_SOLID, 1, pal.highlight));
    replace_if_valid(pen_face_, ::CreatePen(PS_SOLID, 1, pal.chrome_face));
    replace_if_valid(pen_sh_, ::CreatePen(PS_SOLID, 1, pal.shadow));
    replace_if_valid(pen_dark_, ::CreatePen(PS_SOLID, 1, pal.dark_shadow));
    replace_if_valid(pen_frame_dark_, ::CreatePen(PS_SOLID, 1, pal.frame_outer_shadow));

    const float ui_dip = theme.typography.ui_chrome_dip;
    auto new_ui = font_loader.create_gdi_font(false, ui_dip, scale, FW_MEDIUM, false);
    auto new_bold = font_loader.create_gdi_font(false, ui_dip, scale, FW_BOLD, false);
    return apply_rebuilt_fonts(std::move(new_ui), std::move(new_bold));
}

void ClassicWindowSurface::reload_titlebar_icon(HINSTANCE instance, float dpi_scale) noexcept {
    const float scale = (std::isfinite(dpi_scale) && dpi_scale > 0.0f) ? dpi_scale : 1.0f;
    titlebar_icon_px_ = std::clamp(dip_to_px(16.0f, scale), 16, 256);
    if (instance == nullptr) {
        titlebar_icon_.reset();
        return;
    }
    HICON loaded = static_cast<HICON>(::LoadImageW(
        instance, MAKEINTRESOURCEW(IDI_PIN_NOTES), IMAGE_ICON,
        titlebar_icon_px_, titlebar_icon_px_, LR_DEFAULTCOLOR));
    if (loaded != nullptr) {
        titlebar_icon_.reset(loaded);
    }
}

ID2D1DCRenderTarget* ClassicWindowSurface::ensure_dc_render_target(
    ID2D1Factory* factory) noexcept {
    if (!dc_rt_ && factory != nullptr) {
        dc_rt_ = create_dc_render_target(factory);
    }
    return dc_rt_.get();
}

bool ClassicWindowSurface::ensure_back_buffer(HDC ref_dc, int width, int height) noexcept {
    if (width <= 0 || height <= 0 || width > kMaxBackBufferDimPx || height > kMaxBackBufferDimPx) {
        return false;
    }
    if (!back_dc_) {
        back_dc_.reset(::CreateCompatibleDC(ref_dc));
        if (!back_dc_) {
            return false;
        }
    }
    if (back_dib_ && back_old_bmp_ != nullptr && width <= back_width_ && height <= back_height_) {
        return true;
    }

    if (back_old_bmp_ != nullptr) {
        ::SelectObject(back_dc_.get(), back_old_bmp_);
        back_old_bmp_ = nullptr;
    }
    back_dib_.reset();
    back_width_ = 0;
    back_height_ = 0;

    const int cap_w = (width + 127) & ~127;
    const int cap_h = (height + 127) & ~127;
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = cap_w;
    bmi.bmiHeader.biHeight = -cap_h;  // Top-down 32bpp BGRA DIB for Direct2D BindDC
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    back_dib_.reset(::CreateDIBSection(ref_dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0));
    if (!back_dib_ || bits == nullptr) {
        back_dib_.reset();
        return false;
    }
    HGDIOBJ prev = ::SelectObject(back_dc_.get(), back_dib_.get());
    if (prev == nullptr || prev == HGDI_ERROR) {
        back_dib_.reset();
        return false;
    }
    back_old_bmp_ = prev;
    back_width_ = cap_w;
    back_height_ = cap_h;
    return true;
}

void ClassicWindowSurface::trim_back_buffer_if_oversized(int client_width,
                                                         int client_height,
                                                         int slack_px) noexcept {
    if (!back_dib_ || client_width < 0 || client_height < 0 || slack_px < 0) {
        return;
    }
    if (back_width_ - client_width > slack_px || back_height_ - client_height > slack_px) {
        release_back_buffer();
    }
}

void ClassicWindowSurface::release_back_buffer() noexcept {
    if (back_dc_ && back_old_bmp_ != nullptr) {
        ::SelectObject(back_dc_.get(), back_old_bmp_);
        back_old_bmp_ = nullptr;
    }
    back_dib_.reset();
    back_dc_.reset();
    back_width_ = 0;
    back_height_ = 0;
}

void ClassicWindowSurface::release_all_render_resources() noexcept {
    dc_rt_.reset();
    release_back_buffer();
}

void ClassicWindowSurface::paint_title_bar(
    HDC dc,
    const core::RectDip& title_bar_dip,
    float scale,
    bool active,
    bool zoomed,
    std::wstring_view caption,
    const std::array<ClassicCaptionButtonSpec, 6>& caption_buttons,
    int pressed_title_button,
    const ThemePalette& pal) const noexcept {
    if (dc == nullptr) {
        return;
    }

    const float safe_scale = (std::isfinite(scale) && scale > 0.0f) ? scale : 1.0f;
    const RECT title_rc = to_win_rect(title_bar_dip, safe_scale);
    fill_horizontal_gradient(dc, title_rc,
                             active ? pal.title_active_left : pal.title_inactive_left,
                             active ? pal.title_active_right : pal.title_inactive_right);

    const int title_h = static_cast<int>(title_rc.bottom - title_rc.top);
    const int icon_draw_px = (title_h > 2) ? (std::min)(title_h - 2, titlebar_icon_px_) : 0;
    const int icon_x = title_rc.left + dip_to_px(2.0f, safe_scale);
    const int icon_y = title_rc.top + (title_h - icon_draw_px) / 2;
    HICON draw_icon = effective_titlebar_icon();
    if (draw_icon != nullptr && icon_draw_px > 0) {
        ::DrawIconEx(dc, icon_x, icon_y, draw_icon, icon_draw_px, icon_draw_px, 0, nullptr,
                     DI_NORMAL);
    }

    HGDIOBJ old_font = font_ui_bold_ ? ::SelectObject(dc, font_ui_bold_.get()) : nullptr;
    const int prev_bk_mode = ::SetBkMode(dc, TRANSPARENT);
    const COLORREF prev_text_color =
        ::SetTextColor(dc, active ? pal.title_text : pal.title_inactive_text);

    RECT text_rc = title_rc;
    text_rc.left = icon_x + ((draw_icon != nullptr && icon_draw_px > 0)
                                 ? (icon_draw_px + dip_to_px(4.0f, safe_scale))
                                 : dip_to_px(4.0f, safe_scale));
    text_rc.right = std::max<LONG>(
        text_rc.left,
        static_cast<LONG>(caption_buttons[0].rect.x - dip_to_px(4.0f, safe_scale)));
    if (text_rc.right > text_rc.left && !caption.empty()) {
        const int text_len = static_cast<int>(
            std::min<std::size_t>(caption.size(),
                                  static_cast<std::size_t>((std::numeric_limits<int>::max)())));
        ::DrawTextW(dc, caption.data(), text_len, &text_rc,
                    DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    }

    paint_win98_caption_buttons(dc, caption_buttons, pressed_title_button, zoomed, safe_scale, pal,
                                brush_chrome_.get(), pen_hi_.get(), pen_face_.get(), pen_sh_.get(),
                                pen_dark_.get());

    ::SetTextColor(dc, prev_text_color);
    if (prev_bk_mode != 0) {
        ::SetBkMode(dc, prev_bk_mode);
    }
    if (old_font != nullptr) {
        ::SelectObject(dc, old_font);
    }
}

}  // namespace pin_notes::ui
