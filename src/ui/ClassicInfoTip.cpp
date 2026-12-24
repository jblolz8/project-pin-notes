#include "ui/ClassicInfoTip.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>

namespace pin_notes::ui {

namespace {

float sanitize_dpi(float dpi_scale) noexcept {
    if (!std::isfinite(dpi_scale) || dpi_scale <= 0.0f) {
        return 1.0f;
    }
    return std::min(dpi_scale, 16.0f);
}

bool rects_equal(const RECT& a, const RECT& b) noexcept {
    return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
}

}  // namespace

ClassicInfoTip::~ClassicInfoTip() noexcept {
    destroy();
}

bool ClassicInfoTip::create(HINSTANCE instance,
                            const FontLoader* font_loader,
                            const Theme* theme) {
    destroy();

    HINSTANCE hinst = (instance != nullptr) ? instance : ::GetModuleHandleW(nullptr);
    font_loader_ = font_loader;
    theme_ = (theme != nullptr) ? theme : &default_win98_theme();

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_SAVEBITS;
    wc.lpfnWndProc = &ClassicInfoTip::static_wnd_proc;
    wc.hInstance = hinst;
    wc.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    wc.lpszClassName = kWindowClassName;

    if (::RegisterClassExW(&wc) == 0 && ::GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return false;
    }

    const DWORD ex_style = WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST;
    const DWORD style = WS_POPUP;
    // Strictly unowned (hwndParent = nullptr) so Desktop-Pinned owners never trap the tooltip.
    hwnd_ = ::CreateWindowExW(ex_style, kWindowClassName, L"", style, 0, 0, 1, 1, nullptr, nullptr,
                              hinst, this);
    if (hwnd_ == nullptr) {
        return false;
    }

    rebuild_gdi_resources(1.0f);
    return true;
}

void ClassicInfoTip::destroy() noexcept {
    cancel_timer();
    shown_ = false;
    active_zone_id_ = -1;
    owner_hwnd_ = nullptr;
    text_.clear();
    anchor_client_rc_ = RECT{};
    popup_rect_screen_ = RECT{};
    if (hwnd_ != nullptr && ::IsWindow(hwnd_) != FALSE) {
        ::DestroyWindow(hwnd_);
    }
    hwnd_ = nullptr;
    brush_bg_.reset();
    brush_border_.reset();
    font_ui_.reset();
    resource_dpi_scale_ = 0.0f;
}

void ClassicInfoTip::rebuild_gdi_resources(float dpi_scale) noexcept {
    const float scale = sanitize_dpi(dpi_scale);
    if (brush_bg_ && brush_border_ && font_ui_ &&
        std::fabs(resource_dpi_scale_ - scale) < 0.01f) {
        return;
    }
    const ThemePalette& pal = theme_->palette;
    brush_bg_.reset(::CreateSolidBrush(pal.banner_warning_bg));
    brush_border_.reset(::CreateSolidBrush(pal.dark_shadow));

    const float ui_dip = theme_->typography.ui_chrome_dip;
    const FontLoader fallback_loader{};
    const FontLoader& loader = (font_loader_ != nullptr) ? *font_loader_ : fallback_loader;
    font_ui_ = loader.create_gdi_font(false, ui_dip, scale, FW_NORMAL, false);
    resource_dpi_scale_ = scale;
}

void ClassicInfoTip::cancel_timer() noexcept {
    if (timer_armed_ && hwnd_ != nullptr && ::IsWindow(hwnd_) != FALSE) {
        ::KillTimer(hwnd_, kHoverTimerId);
    }
    timer_armed_ = false;
}

void ClassicInfoTip::update_hover(HWND owner,
                                  int zone_id,
                                  const RECT& anchor_client_rc,
                                  std::wstring_view text,
                                  float dpi_scale) {
    if (hwnd_ == nullptr || ::IsWindow(hwnd_) == FALSE || owner == nullptr ||
        ::IsWindow(owner) == FALSE || zone_id < 0 || text.empty()) {
        hide();
        return;
    }

    const float scale = sanitize_dpi(dpi_scale);
    const bool same_target = (owner_hwnd_ == owner && active_zone_id_ == zone_id &&
                              text_ == text && rects_equal(anchor_client_rc_, anchor_client_rc) &&
                              std::fabs(dpi_scale_ - scale) < 0.01f);
    if (same_target && (shown_ || timer_armed_)) {
        return;
    }

    owner_hwnd_ = owner;
    active_zone_id_ = zone_id;
    anchor_client_rc_ = anchor_client_rc;
    text_.assign(text);
    dpi_scale_ = scale;

    if (shown_) {
        show_current_target();
        return;
    }

    cancel_timer();
    if (::SetTimer(hwnd_, kHoverTimerId, kDefaultHoverDelayMs, nullptr) != 0) {
        timer_armed_ = true;
    }
}

void ClassicInfoTip::show_now(HWND owner,
                              int zone_id,
                              const RECT& anchor_client_rc,
                              std::wstring_view text,
                              float dpi_scale) {
    if (hwnd_ == nullptr || ::IsWindow(hwnd_) == FALSE || owner == nullptr ||
        ::IsWindow(owner) == FALSE || zone_id < 0 || text.empty()) {
        hide();
        return;
    }

    cancel_timer();
    owner_hwnd_ = owner;
    active_zone_id_ = zone_id;
    anchor_client_rc_ = anchor_client_rc;
    text_.assign(text);
    dpi_scale_ = sanitize_dpi(dpi_scale);
    show_current_target();
}

void ClassicInfoTip::hide() noexcept {
    cancel_timer();
    shown_ = false;
    active_zone_id_ = -1;
    owner_hwnd_ = nullptr;
    text_.clear();
    anchor_client_rc_ = RECT{};
    popup_rect_screen_ = RECT{};
    if (hwnd_ != nullptr && ::IsWindow(hwnd_) != FALSE && ::IsWindowVisible(hwnd_) != FALSE) {
        ::ShowWindow(hwnd_, SW_HIDE);
    }
}

RECT ClassicInfoTip::compute_popup_rect(const RECT& anchor_screen,
                                        int tip_w,
                                        int tip_h,
                                        const RECT& work_area,
                                        int offset_px) noexcept {
    const std::int64_t work_l = static_cast<std::int64_t>(work_area.left);
    const std::int64_t work_t = static_cast<std::int64_t>(work_area.top);
    const std::int64_t work_r =
        std::max<std::int64_t>(work_l, static_cast<std::int64_t>(work_area.right));
    const std::int64_t work_b =
        std::max<std::int64_t>(work_t, static_cast<std::int64_t>(work_area.bottom));
    const std::int64_t work_w = work_r - work_l;
    const std::int64_t work_h = work_b - work_t;

    std::int64_t w = std::max<std::int64_t>(1, static_cast<std::int64_t>(tip_w));
    std::int64_t h = std::max<std::int64_t>(1, static_cast<std::int64_t>(tip_h));
    if (work_w > 0) {
        w = std::min(w, work_w);
    }
    if (work_h > 0) {
        h = std::min(h, work_h);
    }

    const std::int64_t gap = std::max<std::int64_t>(0, static_cast<std::int64_t>(offset_px));

    std::int64_t x = static_cast<std::int64_t>(anchor_screen.left);
    std::int64_t y = static_cast<std::int64_t>(anchor_screen.bottom) + gap;

    const std::int64_t above_y = static_cast<std::int64_t>(anchor_screen.top) - gap - h;
    if (y + h > work_b && above_y >= work_t) {
        y = above_y;
    }

    const std::int64_t max_x = std::max<std::int64_t>(work_l, work_r - w);
    const std::int64_t max_y = std::max<std::int64_t>(work_t, work_b - h);
    x = std::clamp(x, work_l, max_x);
    y = std::clamp(y, work_t, max_y);

    constexpr std::int64_t kLongMin = static_cast<std::int64_t>((std::numeric_limits<LONG>::min)());
    constexpr std::int64_t kLongMax = static_cast<std::int64_t>((std::numeric_limits<LONG>::max)());
    const std::int64_t clamped_l = std::clamp(x, kLongMin, kLongMax);
    const std::int64_t clamped_t = std::clamp(y, kLongMin, kLongMax);
    const std::int64_t clamped_r = std::clamp(clamped_l + w, clamped_l, kLongMax);
    const std::int64_t clamped_b = std::clamp(clamped_t + h, clamped_t, kLongMax);

    return RECT{static_cast<LONG>(clamped_l), static_cast<LONG>(clamped_t),
                static_cast<LONG>(clamped_r), static_cast<LONG>(clamped_b)};
}

void ClassicInfoTip::show_current_target() noexcept {
    if (hwnd_ == nullptr || ::IsWindow(hwnd_) == FALSE || owner_hwnd_ == nullptr ||
        ::IsWindow(owner_hwnd_) == FALSE || text_.empty()) {
        hide();
        return;
    }

    rebuild_gdi_resources(dpi_scale_);

    // Measure text tightly in an offscreen screen DC.
    int text_w = 0;
    int text_h = 0;
    if (HDC screen_dc = ::GetDC(nullptr); screen_dc != nullptr) {
        HGDIOBJ old_font = font_ui_ ? ::SelectObject(screen_dc, font_ui_.get()) : nullptr;
        RECT calc{0, 0, 0, 0};
        ::DrawTextW(screen_dc, text_.c_str(), static_cast<int>(text_.size()), &calc,
                    DT_CALCRECT | DT_SINGLELINE | DT_NOPREFIX);
        text_w = static_cast<int>(calc.right - calc.left);
        text_h = static_cast<int>(calc.bottom - calc.top);
        if (old_font != nullptr) {
            ::SelectObject(screen_dc, old_font);
        }
        ::ReleaseDC(nullptr, screen_dc);
    }

    const int pad_x = std::max(4, dip_to_px(5.0f, dpi_scale_));
    const int pad_y = std::max(2, dip_to_px(3.0f, dpi_scale_));
    const int border = 1;
    const int tip_w = std::max(16, text_w + pad_x * 2 + border * 2);
    const int tip_h = std::max(14, text_h + pad_y * 2 + border * 2);

    POINT tl{anchor_client_rc_.left, anchor_client_rc_.top};
    POINT br{anchor_client_rc_.right, anchor_client_rc_.bottom};
    ::ClientToScreen(owner_hwnd_, &tl);
    ::ClientToScreen(owner_hwnd_, &br);
    const RECT anchor_screen{tl.x, tl.y, br.x, br.y};

    RECT work_area{0, 0, ::GetSystemMetrics(SM_CXSCREEN), ::GetSystemMetrics(SM_CYSCREEN)};
    HMONITOR mon = ::MonitorFromRect(&anchor_screen, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (mon != nullptr && ::GetMonitorInfoW(mon, &mi) != FALSE) {
        work_area = mi.rcWork;
    }

    const int gap = std::max(2, dip_to_px(4.0f, dpi_scale_));
    popup_rect_screen_ = compute_popup_rect(anchor_screen, tip_w, tip_h, work_area, gap);
    shown_ = true;

    // Never flash a visible popup when owner is hidden (e.g., headless tests or tray-hidden window).
    const bool owner_visible = (::IsWindowVisible(owner_hwnd_) != FALSE);
    const UINT flags = SWP_NOACTIVATE | (owner_visible ? SWP_SHOWWINDOW : SWP_HIDEWINDOW);
    ::SetWindowPos(hwnd_, HWND_TOPMOST, popup_rect_screen_.left, popup_rect_screen_.top,
                   popup_rect_screen_.right - popup_rect_screen_.left,
                   popup_rect_screen_.bottom - popup_rect_screen_.top, flags);
    if (owner_visible) {
        ::InvalidateRect(hwnd_, nullptr, FALSE);
        ::UpdateWindow(hwnd_);
    }
}

void ClassicInfoTip::paint_to_dc(HDC dc, const RECT& client_rc) const noexcept {
    if (dc == nullptr || client_rc.right <= client_rc.left || client_rc.bottom <= client_rc.top) {
        return;
    }
    const ThemePalette& pal = theme_->palette;
    if (brush_bg_) {
        ::FillRect(dc, &client_rc, brush_bg_.get());
    }
    if (brush_border_) {
        ::FrameRect(dc, &client_rc, brush_border_.get());
    }

    if (!text_.empty()) {
        HGDIOBJ old_font = font_ui_ ? ::SelectObject(dc, font_ui_.get()) : nullptr;
        ::SetBkMode(dc, TRANSPARENT);
        ::SetTextColor(dc, pal.text_primary);
        RECT trc = client_rc;
        const int inset_x = std::max(4, dip_to_px(5.0f, dpi_scale_)) + 1;
        trc.left += inset_x;
        trc.right -= inset_x;
        if (trc.right > trc.left) {
            ::DrawTextW(dc, text_.c_str(), static_cast<int>(text_.size()), &trc,
                        DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        }
        if (old_font != nullptr) {
            ::SelectObject(dc, old_font);
        }
    }
}

LRESULT CALLBACK ClassicInfoTip::static_wnd_proc(HWND hwnd,
                                                 UINT msg,
                                                 WPARAM wparam,
                                                 LPARAM lparam) {
    ClassicInfoTip* self = nullptr;
    if (msg == WM_NCCREATE) {
        const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lparam);
        self = static_cast<ClassicInfoTip*>(cs->lpCreateParams);
        ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        if (self != nullptr) {
            self->hwnd_ = hwnd;
        }
    } else {
        self = reinterpret_cast<ClassicInfoTip*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    if (self != nullptr) {
        const LRESULT res = self->wnd_proc(hwnd, msg, wparam, lparam);
        if (msg == WM_NCDESTROY) {
            ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        }
        return res;
    }
    return ::DefWindowProcW(hwnd, msg, wparam, lparam);
}

LRESULT ClassicInfoTip::wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    switch (msg) {
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;

        case WM_NCHITTEST:
            return HTTRANSPARENT;

        case WM_TIMER:
            if (wparam == kHoverTimerId) {
                cancel_timer();
                show_current_target();
                return 0;
            }
            break;

        case WM_ERASEBKGND:
            return 1;

        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC dc = ::BeginPaint(hwnd, &ps);
            RECT cr{};
            if (::GetClientRect(hwnd, &cr) != FALSE) {
                paint_to_dc(dc, cr);
            }
            ::EndPaint(hwnd, &ps);
            return 0;
        }

        case WM_DESTROY:
            cancel_timer();
            shown_ = false;
            hwnd_ = nullptr;
            return 0;

        default:
            break;
    }
    return ::DefWindowProcW(hwnd, msg, wparam, lparam);
}

}  // namespace pin_notes::ui
