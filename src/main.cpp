#include "core/LayoutModel.hpp"
#include "core/NoteTypes.hpp"
#include "platform/FileWatcher.hpp"
#include "platform/SingleInstance.hpp"
#include "platform/StartupRegistry.hpp"
#include "platform/TrayController.hpp"
#include "platform/Win32Handles.hpp"
#include "platform/WindowLayerManager.hpp"
#include "resource.h"
#include "ui/BorderlessChrome.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cwchar>
#include <limits>

namespace {

using namespace pin_notes::core;
using namespace pin_notes::platform;
using namespace pin_notes::ui;

constexpr wchar_t kWindowClassName[] = L"PinNotesStage2LiveShellClass";
constexpr int kResizeBorderDip = 6;
constexpr int kMinWindowWidthDip = 360;
constexpr int kMinWindowHeightDip = 240;
constexpr UINT_PTR kFileWatcherDebounceTimerId = 1;

// Authentic Windows 98 Classic 100%-opaque palette tokens.
constexpr COLORREF kColorChrome = RGB(212, 208, 200);            // #D4D0C8 3D face
constexpr COLORREF kColorTitleActiveLeft = RGB(0, 0, 128);       // #000080
constexpr COLORREF kColorTitleActiveRight = RGB(16, 132, 208);   // #1084D0
constexpr COLORREF kColorTitleInactiveLeft = RGB(128, 128, 128); // #808080
constexpr COLORREF kColorTitleInactiveRight = RGB(181, 181, 181);// #B5B5B5
constexpr COLORREF kColorHighlight = RGB(255, 255, 255);         // #FFFFFF
constexpr COLORREF kColorShadow = RGB(128, 128, 128);            // #808080
constexpr COLORREF kColorDarkShadow = RGB(0, 0, 0);              // #000000
constexpr COLORREF kColorSurface = RGB(255, 255, 255);           // #FFFFFF
constexpr COLORREF kColorText = RGB(0, 0, 0);
constexpr COLORREF kColorTitleText = RGB(255, 255, 255);

struct Win98ChromeMetrics {
    float outer_inset_dip = 5.0f;   // 2px raised 3D outer frame + 3px #D4D0C8 gutter (0 when maximized)
    float title_strip_dip = 22.0f;  // Compact classic Win98 title strip inside the inset
    float title_gap_dip = 2.0f;     // Thin #D4D0C8 separator between title bar and sunken panels
    float button_pad_dip = 2.0f;    // Inner button padding (5 + 2 = 7px >= 6px resize border at 100% DPI)
    int caption_height_dip = 27;    // Total caption height from window top for ChromeHitConfig
};

Win98ChromeMetrics win98_chrome_metrics(bool maximized) noexcept {
    Win98ChromeMetrics m{};
    m.outer_inset_dip = maximized ? 0.0f : 5.0f;
    m.title_strip_dip = 22.0f;
    m.title_gap_dip = 2.0f;
    m.button_pad_dip = 2.0f;
    m.caption_height_dip = static_cast<int>(std::lround(m.outer_inset_dip + m.title_strip_dip));
    return m;
}

MainWindowLayout compute_win98_layout(SizeDip client_dip, bool maximized) noexcept {
    const Win98ChromeMetrics cm = win98_chrome_metrics(maximized);
    const float inset = cm.outer_inset_dip;
    const SizeDip inner_dip{
        std::max(0.0f, client_dip.width - inset * 2.0f),
        std::max(0.0f, client_dip.height - inset * 2.0f),
    };

    LayoutMetrics metrics{};
    metrics.title_bar_height = cm.title_strip_dip + cm.title_gap_dip;
    metrics.splitter_thickness = 3.0f;

    MainWindowLayout layout =
        compute_main_layout(inner_dip, NoteFormat::Markdown, ChaptersVisibility::Expanded, metrics);

    auto shift_rect = [inset](RectDip& r) noexcept {
        if (!r.empty()) {
            r.x += inset;
            r.y += inset;
        }
    };

    shift_rect(layout.title_bar);
    layout.title_bar.height = std::min(layout.title_bar.height, cm.title_strip_dip);
    shift_rect(layout.left_panel);
    shift_rect(layout.left_splitter);
    shift_rect(layout.middle_panel);
    shift_rect(layout.chapters_splitter);
    shift_rect(layout.chapters_panel);
    return layout;
}

enum class TitleButtonId : std::size_t {
    LayerNormal = 0,
    LayerTop = 1,
    LayerDesktop = 2,
    Minimize = 3,
    Maximize = 4,
    Close = 5,
    Count = 6,
};

struct TitleButton {
    TitleButtonId id = TitleButtonId::LayerNormal;
    RectPx rect{};
    const wchar_t* label = L"";
    bool active = false;
};

int dip_to_px(float dip, float dpi_scale) noexcept {
    return static_cast<int>(std::lround(static_cast<double>(dip) * static_cast<double>(dpi_scale)));
}

RECT to_win_rect(const RectDip& r, float dpi_scale) noexcept {
    const int left = dip_to_px(r.x, dpi_scale);
    const int top = dip_to_px(r.y, dpi_scale);
    const int right = dip_to_px(r.x + r.width, dpi_scale);
    const int bottom = dip_to_px(r.y + r.height, dpi_scale);
    return RECT{left, top, right, bottom};
}

RECT to_win_rect(const RectPx& r) noexcept {
    return RECT{r.x, r.y, r.x + r.width, r.y + r.height};
}

bool contains_px(const RectPx& r, int x, int y) noexcept {
    return r.width > 0 && r.height > 0 &&
           x >= r.x && x < r.x + r.width &&
           y >= r.y && y < r.y + r.height;
}

void draw_bevel(HDC dc, const RECT& rc, bool sunken,
                HPEN pen_hi, HPEN pen_face, HPEN pen_sh, HPEN pen_dark) noexcept {
    if (rc.right - rc.left < 2 || rc.bottom - rc.top < 2) {
        return;
    }

    // Authentic Win98 3D bevel polarity:
    //  - EDGE_SUNKEN: outer TL=#808080, inner TL=#000000, outer BR=#FFFFFF, inner BR=#D4D0C8
    //  - EDGE_RAISED: outer TL=#FFFFFF, inner TL=#D4D0C8, outer BR=#000000, inner BR=#808080
    HGDIOBJ old_pen = ::SelectObject(dc, sunken ? pen_sh : pen_hi);
    ::MoveToEx(dc, rc.left, rc.bottom - 1, nullptr);
    ::LineTo(dc, rc.left, rc.top);
    ::LineTo(dc, rc.right - 1, rc.top);

    ::SelectObject(dc, sunken ? pen_hi : pen_dark);
    ::MoveToEx(dc, rc.right - 1, rc.top, nullptr);
    ::LineTo(dc, rc.right - 1, rc.bottom - 1);
    ::LineTo(dc, rc.left - 1, rc.bottom - 1);

    if (rc.right - rc.left >= 4 && rc.bottom - rc.top >= 4) {
        ::SelectObject(dc, sunken ? pen_dark : pen_face);
        ::MoveToEx(dc, rc.left + 1, rc.bottom - 2, nullptr);
        ::LineTo(dc, rc.left + 1, rc.top + 1);
        ::LineTo(dc, rc.right - 2, rc.top + 1);

        ::SelectObject(dc, sunken ? pen_face : pen_sh);
        ::MoveToEx(dc, rc.right - 2, rc.top + 1, nullptr);
        ::LineTo(dc, rc.right - 2, rc.bottom - 2);
        ::LineTo(dc, rc.left, rc.bottom - 2);
    }

    ::SelectObject(dc, old_pen);
}

void fill_horizontal_gradient(HDC dc, const RECT& rc,
                              COLORREF left_color, COLORREF right_color) noexcept {
    const int width = static_cast<int>(rc.right - rc.left);
    if (width <= 0 || rc.bottom <= rc.top) {
        return;
    }

    const int steps = std::min(width, 64);
    const int denom = std::max(1, steps - 1);
    HBRUSH dc_brush = static_cast<HBRUSH>(::GetStockObject(DC_BRUSH));

    const int r0 = GetRValue(left_color);
    const int g0 = GetGValue(left_color);
    const int b0 = GetBValue(left_color);
    const int r1 = GetRValue(right_color);
    const int g1 = GetGValue(right_color);
    const int b1 = GetBValue(right_color);

    for (int i = 0; i < steps; ++i) {
        const int x0 = rc.left + (i * width) / steps;
        const int x1 = rc.left + ((i + 1) * width) / steps;
        if (x1 <= x0) {
            continue;
        }
        const BYTE r = static_cast<BYTE>(r0 + ((r1 - r0) * i) / denom);
        const BYTE g = static_cast<BYTE>(g0 + ((g1 - g0) * i) / denom);
        const BYTE b = static_cast<BYTE>(b0 + ((b1 - b0) * i) / denom);
        ::SetDCBrushColor(dc, RGB(r, g, b));
        const RECT band{x0, rc.top, x1, rc.bottom};
        ::FillRect(dc, &band, dc_brush);
    }
}

const wchar_t* layer_mode_name(LayerMode mode) noexcept {
    switch (mode) {
        case LayerMode::Normal:
            return L"Normal";
        case LayerMode::AlwaysOnTop:
            return L"AlwaysOnTop";
        case LayerMode::DesktopPinned:
            return L"DesktopPinned";
    }
    return L"Unknown";
}

class Stage2LiveShell {
public:
    explicit Stage2LiveShell(UINT single_instance_wakeup_msg)
        : taskbar_created_msg_(::RegisterWindowMessageW(L"TaskbarCreated")),
          single_instance_wakeup_msg_(single_instance_wakeup_msg),
          brush_chrome_(::CreateSolidBrush(kColorChrome)),
          brush_surface_(::CreateSolidBrush(kColorSurface)),
          pen_highlight_(::CreatePen(PS_SOLID, 1, kColorHighlight)),
          pen_face_(::CreatePen(PS_SOLID, 1, kColorChrome)),
          pen_shadow_(::CreatePen(PS_SOLID, 1, kColorShadow)),
          pen_dark_shadow_(::CreatePen(PS_SOLID, 1, kColorDarkShadow)) {}

    bool create(HINSTANCE instance, int cmd_show) {
        instance_ = instance;

        HICON class_big = static_cast<HICON>(::LoadImageW(
            instance, MAKEINTRESOURCEW(IDI_PIN_NOTES), IMAGE_ICON,
            ::GetSystemMetrics(SM_CXICON), ::GetSystemMetrics(SM_CYICON),
            LR_DEFAULTCOLOR | LR_SHARED));
        if (class_big == nullptr) {
            class_big = ::LoadIconW(nullptr, IDI_APPLICATION);
        }

        HICON class_small = static_cast<HICON>(::LoadImageW(
            instance, MAKEINTRESOURCEW(IDI_PIN_NOTES), IMAGE_ICON,
            ::GetSystemMetrics(SM_CXSMICON), ::GetSystemMetrics(SM_CYSMICON),
            LR_DEFAULTCOLOR | LR_SHARED));
        if (class_small == nullptr) {
            class_small = class_big;
        }
        fallback_small_icon_ = class_small;

        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.style = CS_HREDRAW | CS_VREDRAW;
        wc.lpfnWndProc = &Stage2LiveShell::static_wnd_proc;
        wc.hInstance = instance;
        wc.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
        wc.hIcon = class_big;
        wc.hIconSm = class_small;
        wc.hbrBackground = nullptr;
        wc.lpszClassName = kWindowClassName;

        if (::RegisterClassExW(&wc) == 0 && ::GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
            return false;
        }

        const DWORD style =
            WS_POPUP | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_SYSMENU;
        hwnd_ = ::CreateWindowExW(
            0, kWindowClassName, L"Pin Notes — Stage 2 Live Shell", style,
            120, 120, 960, 640, nullptr, nullptr, instance, this);
        if (hwnd_ == nullptr) {
            return false;
        }

        ::SendMessageW(hwnd_, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(class_big));
        ::SendMessageW(hwnd_, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(class_small));

        const float initial_scale = get_window_dpi_scale(hwnd_);
        layer_manager_.set_hwnd(hwnd_);
        tray_controller_.init(hwnd_, kDefaultTrayCallbackMessage, class_small, L"Pin Notes");
        file_watcher_.start(hwnd_, kDefaultFileWatcherNotifyMessage);
        rebuild_fonts(initial_scale);
        reload_titlebar_icon(initial_scale);
        recompute_buttons();

        ::ShowWindow(hwnd_, cmd_show);
        ::UpdateWindow(hwnd_);
        layer_manager_.set_visible(::IsWindowVisible(hwnd_) != FALSE);
        layer_manager_.apply_mode(LayerMode::Normal);
        ::InvalidateRect(hwnd_, nullptr, FALSE);
        return true;
    }

private:
    static LRESULT CALLBACK static_wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
        Stage2LiveShell* self = nullptr;
        if (msg == WM_NCCREATE) {
            const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lparam);
            self = static_cast<Stage2LiveShell*>(cs->lpCreateParams);
            ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
            if (self != nullptr) {
                self->hwnd_ = hwnd;
                self->layer_manager_.set_hwnd(hwnd);
            }
        } else {
            self = reinterpret_cast<Stage2LiveShell*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        }

        if (self != nullptr) {
            return self->wnd_proc(hwnd, msg, wparam, lparam);
        }
        return ::DefWindowProcW(hwnd, msg, wparam, lparam);
    }

    void rebuild_fonts(float dpi_scale) {
        const float scale = (std::isfinite(dpi_scale) && dpi_scale > 0.0f) ? dpi_scale : 1.0f;
        const int ui_height = -std::max(11, dip_to_px(12.0f, scale));
        const int body_height = -std::max(16, dip_to_px(16.0f, scale));

        font_ui_.reset(::CreateFontW(
            ui_height, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
            DEFAULT_PITCH | FF_SWISS, L"Segoe UI"));
        font_body_.reset(::CreateFontW(
            body_height, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
            FIXED_PITCH | FF_MODERN, L"Consolas"));
    }

    void reload_titlebar_icon(float dpi_scale) {
        const float scale = (std::isfinite(dpi_scale) && dpi_scale > 0.0f) ? dpi_scale : 1.0f;
        titlebar_icon_px_ = std::max(16, dip_to_px(16.0f, scale));
        HICON loaded = static_cast<HICON>(::LoadImageW(
            instance_, MAKEINTRESOURCEW(IDI_PIN_NOTES), IMAGE_ICON,
            titlebar_icon_px_, titlebar_icon_px_, LR_DEFAULTCOLOR));
        titlebar_icon_.reset(loaded);
    }

    void recompute_buttons() {
        RECT cr{};
        if (hwnd_ == nullptr || ::GetClientRect(hwnd_, &cr) == FALSE) {
            return;
        }

        const float scale = get_window_dpi_scale(hwnd_);
        const bool zoomed = (::IsZoomed(hwnd_) != FALSE);
        const Win98ChromeMetrics cm = win98_chrome_metrics(zoomed);
        const int width = static_cast<int>(cr.right - cr.left);
        const int height = static_cast<int>(cr.bottom - cr.top);
        const SizeDip client_dip{
            static_cast<float>(width) / scale,
            static_cast<float>(height) / scale,
        };
        const RECT title_rc = to_win_rect(compute_win98_layout(client_dip, zoomed).title_bar, scale);
        const int title_top = static_cast<int>(title_rc.top);
        const int title_h = static_cast<int>(title_rc.bottom - title_rc.top);
        const int pad = std::max(2, dip_to_px(cm.button_pad_dip, scale));
        const int btn_h = std::max(14, title_h - pad * 2);
        const int sys_w = std::max(18, dip_to_px(18.0f, scale));
        const int mode_w = std::max(48, dip_to_px(54.0f, scale));
        const int gap = std::max(2, dip_to_px(2.0f, scale));
        const int y = title_top + (title_h - btn_h) / 2;

        int cursor_x = static_cast<int>(title_rc.right) - pad;
        auto place_right = [&](TitleButtonId id, int w, const wchar_t* label, bool active) {
            cursor_x -= w;
            buttons_[static_cast<std::size_t>(id)] = TitleButton{
                id,
                RectPx{cursor_x, y, w, btn_h},
                label,
                active,
            };
            cursor_x -= gap;
        };

        const LayerMode req = layer_manager_.requested_layer();

        place_right(TitleButtonId::Close, sys_w, L"X", false);
        place_right(TitleButtonId::Maximize, sys_w, zoomed ? L"\u25A3" : L"\u25A1", false);
        place_right(TitleButtonId::Minimize, sys_w, L"_", false);

        cursor_x -= dip_to_px(6.0f, scale);
        place_right(TitleButtonId::LayerDesktop, mode_w + dip_to_px(6.0f, scale), L"Desktop",
                    req == LayerMode::DesktopPinned);
        place_right(TitleButtonId::LayerTop, mode_w - dip_to_px(12.0f, scale), L"Top",
                    req == LayerMode::AlwaysOnTop);
        place_right(TitleButtonId::LayerNormal, mode_w, L"Normal",
                    req == LayerMode::Normal);

        for (std::size_t i = 0; i < buttons_.size(); ++i) {
            interactive_rects_[i] = buttons_[i].rect;
        }
    }

    int hit_button_index(int x, int y) const noexcept {
        for (std::size_t i = 0; i < buttons_.size(); ++i) {
            if (contains_px(buttons_[i].rect, x, y)) {
                return static_cast<int>(i);
            }
        }
        return -1;
    }

    void trigger_button(TitleButtonId id) {
        switch (id) {
            case TitleButtonId::LayerNormal:
                layer_manager_.apply_mode(LayerMode::Normal);
                break;
            case TitleButtonId::LayerTop:
                layer_manager_.apply_mode(LayerMode::AlwaysOnTop);
                break;
            case TitleButtonId::LayerDesktop:
                layer_manager_.apply_mode(LayerMode::DesktopPinned);
                break;
            case TitleButtonId::Minimize:
                ::ShowWindow(hwnd_, SW_MINIMIZE);
                break;
            case TitleButtonId::Maximize:
                ::ShowWindow(hwnd_, ::IsZoomed(hwnd_) ? SW_RESTORE : SW_MAXIMIZE);
                break;
            case TitleButtonId::Close:
                ::PostMessageW(hwnd_, WM_CLOSE, 0, 0);
                break;
            case TitleButtonId::Count:
                break;
        }
        recompute_buttons();
        ::InvalidateRect(hwnd_, nullptr, FALSE);
    }

    void paint_window(HDC target_dc) {
        RECT cr{};
        ::GetClientRect(hwnd_, &cr);
        const int width = static_cast<int>(cr.right - cr.left);
        const int height = static_cast<int>(cr.bottom - cr.top);
        if (width <= 0 || height <= 0) {
            return;
        }

        if (!back_dc_) {
            back_dc_.reset(::CreateCompatibleDC(target_dc));
        }
        if (back_dc_ && (!back_bmp_ || width > back_width_ || height > back_height_)) {
            const int cap_w = (width + 127) & ~127;
            const int cap_h = (height + 127) & ~127;
            back_bmp_.reset(::CreateCompatibleBitmap(target_dc, cap_w, cap_h));
            back_width_ = back_bmp_ ? cap_w : 0;
            back_height_ = back_bmp_ ? cap_h : 0;
        }
        HDC dc = target_dc;
        HGDIOBJ old_bmp = nullptr;
        if (back_dc_ && back_bmp_) {
            dc = back_dc_.get();
            old_bmp = ::SelectObject(dc, back_bmp_.get());
        }

        const float scale = get_window_dpi_scale(hwnd_);
        const bool zoomed = (::IsZoomed(hwnd_) != FALSE);
        const SizeDip client_dip{
            static_cast<float>(width) / scale,
            static_cast<float>(height) / scale,
        };
        const MainWindowLayout layout = compute_win98_layout(client_dip, zoomed);

        // 1. Base authentic Win98 #D4D0C8 chrome & outer gutter fill.
        ::FillRect(dc, &cr, brush_chrome_.get());

        // 2. Stepped horizontal Win98 title bar gradient + Concept D icon + title text.
        const RECT title_rc = to_win_rect(layout.title_bar, scale);
        fill_horizontal_gradient(
            dc, title_rc,
            active_ ? kColorTitleActiveLeft : kColorTitleInactiveLeft,
            active_ ? kColorTitleActiveRight : kColorTitleInactiveRight);

        const int title_h = static_cast<int>(title_rc.bottom - title_rc.top);
        const int icon_draw_px = (title_h > 2) ? std::min(title_h - 2, titlebar_icon_px_) : 0;
        const int icon_x = title_rc.left + dip_to_px(3.0f, scale);
        const int icon_y = title_rc.top + (title_h - icon_draw_px) / 2;
        HICON draw_icon = titlebar_icon_ ? titlebar_icon_.get() : fallback_small_icon_;
        if (draw_icon != nullptr && icon_draw_px > 0) {
            ::DrawIconEx(dc, icon_x, icon_y, draw_icon, icon_draw_px, icon_draw_px,
                         0, nullptr, DI_NORMAL);
        }

        HGDIOBJ old_font = ::SelectObject(dc, font_ui_.get());
        ::SetBkMode(dc, TRANSPARENT);
        ::SetTextColor(dc, kColorTitleText);
        RECT title_text_rc = title_rc;
        title_text_rc.left = icon_x + ((draw_icon != nullptr && icon_draw_px > 0)
                                           ? (icon_draw_px + dip_to_px(5.0f, scale))
                                           : dip_to_px(4.0f, scale));
        title_text_rc.right = std::max<LONG>(
            title_text_rc.left,
            static_cast<LONG>(buttons_[static_cast<std::size_t>(TitleButtonId::LayerNormal)].rect.x -
                              dip_to_px(6.0f, scale)));
        if (title_text_rc.right > title_text_rc.left) {
            ::DrawTextW(dc, L"Pin Notes — Stage 2 Live Shell", -1, &title_text_rc,
                        DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        }

        // 3. Interactive title bar buttons.
        ::SetTextColor(dc, kColorText);
        for (std::size_t i = 0; i < buttons_.size(); ++i) {
            const TitleButton& btn = buttons_[i];
            const RECT brc = to_win_rect(btn.rect);
            const bool is_pressed = (pressed_button_ == static_cast<int>(i)) || btn.active;
            ::FillRect(dc, &brc, brush_chrome_.get());
            draw_bevel(dc, brc, is_pressed,
                       pen_highlight_.get(), pen_face_.get(), pen_shadow_.get(), pen_dark_shadow_.get());
            RECT label_rc = brc;
            if (is_pressed) {
                ::OffsetRect(&label_rc, 1, 1);
            }
            ::DrawTextW(dc, btn.label, -1, &label_rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }

        // 4. 3-panel Win98 chrome regions from core::compute_main_layout.
        if (layout.show_left_panel) {
            const RECT left_rc = to_win_rect(layout.left_panel, scale);
            draw_bevel(dc, left_rc, true,
                       pen_highlight_.get(), pen_face_.get(), pen_shadow_.get(), pen_dark_shadow_.get());
            RECT pad_rc = left_rc;
            ::InflateRect(&pad_rc, -dip_to_px(10.0f, scale), -dip_to_px(10.0f, scale));
            ::DrawTextW(dc, L"Left Panel\n(LayoutModel)\n\nStage 2 Shell", -1, &pad_rc,
                        DT_LEFT | DT_TOP | DT_WORDBREAK);
        }

        const RECT mid_rc = to_win_rect(layout.middle_panel, scale);
        ::FillRect(dc, &mid_rc, brush_surface_.get());
        draw_bevel(dc, mid_rc, true,
                   pen_highlight_.get(), pen_face_.get(), pen_shadow_.get(), pen_dark_shadow_.get());

        if (layout.show_chapters_panel) {
            const RECT chap_rc = to_win_rect(layout.chapters_panel, scale);
            draw_bevel(dc, chap_rc, true,
                       pen_highlight_.get(), pen_face_.get(), pen_shadow_.get(), pen_dark_shadow_.get());
            RECT pad_rc = chap_rc;
            ::InflateRect(&pad_rc, -dip_to_px(10.0f, scale), -dip_to_px(10.0f, scale));
            ::DrawTextW(dc, L"Chapters Panel\n(.md only)", -1, &pad_rc,
                        DT_LEFT | DT_TOP | DT_WORDBREAK);
        }

        // 5. Diagnostic status inside Middle Panel for live Win+D / Aero Snap / DPI playtesting.
        const WindowBounds norm = capture_normal_window_bounds(hwnd_);
        const int dpi_int = static_cast<int>(std::lround(scale * 96.0f));
        wchar_t info_wide[768]{};
        const int written = std::swprintf(
            info_wide, std::size(info_wide),
            L"Stage 2 Live Verification Shell\n"
            L"----------------------------------------\n"
            L"Layer Mode:      %ls\n"
            L"DesktopAttached: %ls\n"
            L"BottomClamped:   %ls\n"
            L"DPI Scale:       %.2fx (%d DPI)\n"
            L"Normal Bounds:   x=%d, y=%d, w=%d, h=%d\n"
            L"Maximized:       %ls\n"
            L"Client Size:     %d x %d px\n"
            L"Tray Active:     %ls\n"
            L"FileWatcher:     %ls (last batch: %zu)\n"
            L"----------------------------------------\n"
            L"Controls:\n"
            L" - Title bar buttons: Normal / Top / Desktop\n"
            L" - Close (X) hides to System Tray; Quit via Tray menu\n"
            L" - Hotkey: Ctrl+Shift+L cycles Layer Mode\n"
            L" - Drag title bar, resize all 8 edges/corners\n"
            L" - Test Win+D in Desktop mode & Aero Snap",
            layer_mode_name(layer_manager_.requested_layer()),
            layer_manager_.desktop_attached() ? L"true" : L"false",
            layer_manager_.should_clamp_to_bottom() ? L"true" : L"false",
            static_cast<double>(scale), dpi_int,
            norm.x, norm.y, norm.width, norm.height,
            (::IsZoomed(hwnd_) != FALSE) ? L"true" : L"false",
            width, height,
            tray_controller_.is_active() ? L"true" : L"false",
            file_watcher_.is_running() ? L"running" : L"stopped",
            last_watcher_batch_count_);

        if (written > 0) {
            ::SelectObject(dc, font_body_.get());
            RECT text_rc = mid_rc;
            ::InflateRect(&text_rc, -dip_to_px(14.0f, scale), -dip_to_px(14.0f, scale));
            ::DrawTextW(dc, info_wide, written, &text_rc,
                        DT_LEFT | DT_TOP | DT_WORDBREAK);
        }

        // 6. Outer 2px raised 3D Win98 window frame when not maximized.
        if (!zoomed) {
            draw_bevel(dc, cr, false,
                       pen_highlight_.get(), pen_face_.get(), pen_shadow_.get(), pen_dark_shadow_.get());
        }

        ::SelectObject(dc, old_font);
        if (old_bmp != nullptr) {
            ::BitBlt(target_dc, 0, 0, width, height, dc, 0, 0, SRCCOPY);
            ::SelectObject(dc, old_bmp);
        }
    }

    void restore_or_focus_main_window() {
        if (hwnd_ == nullptr || ::IsWindow(hwnd_) == FALSE) {
            return;
        }

        const bool is_desktop_pinned = (layer_manager_.requested_layer() == LayerMode::DesktopPinned);
        const bool is_hidden = (::IsWindowVisible(hwnd_) == FALSE) || !layer_manager_.visible();

        if (is_hidden) {
            layer_manager_.set_visible(true);
            if (is_desktop_pinned) {
                const int show_cmd =
                    (::IsZoomed(hwnd_) != FALSE) ? SW_SHOWNA : SW_SHOWNOACTIVATE;
                if (!layer_manager_.desktop_attached()) {
                    layer_manager_.apply_mode(LayerMode::DesktopPinned);
                }
                ::ShowWindow(hwnd_, show_cmd);
                ::SetWindowPos(hwnd_, HWND_BOTTOM, 0, 0, 0, 0,
                               SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
            } else {
                ::ShowWindow(hwnd_, ::IsIconic(hwnd_) ? SW_RESTORE : SW_SHOW);
                ::SetForegroundWindow(hwnd_);
            }
            recompute_buttons();
            ::InvalidateRect(hwnd_, nullptr, FALSE);
            return;
        }

        // Already visible: NEVER demote a visible Desktop-Pinned Main Window (PRODUCT_SPEC.md §3.2).
        if (!is_desktop_pinned) {
            if (::IsIconic(hwnd_) != FALSE) {
                ::ShowWindow(hwnd_, SW_RESTORE);
            }
            ::SetForegroundWindow(hwnd_);
        }
    }

    LRESULT wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
        if (taskbar_created_msg_ != 0 && msg == taskbar_created_msg_) {
            layer_manager_.on_explorer_restarted();
            tray_controller_.on_taskbar_created();
            recompute_buttons();
            ::InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }

        if (single_instance_wakeup_msg_ != 0 && msg == single_instance_wakeup_msg_) {
            restore_or_focus_main_window();
            return 0;
        }

        if (tray_controller_.is_active() && tray_controller_.callback_message() != 0 &&
            msg == tray_controller_.callback_message()) {
            const TrayCallbackResult cb = TrayController::classify_tray_callback(lparam);
            if (cb == TrayCallbackResult::OpenRequested) {
                restore_or_focus_main_window();
            } else if (cb == TrayCallbackResult::ContextMenuRequested) {
                const bool startup_enabled = is_run_on_startup_enabled();
                const TrayMenuAction action =
                    tray_controller_.show_context_menu(hwnd, startup_enabled);
                switch (action) {
                    case TrayMenuAction::Open:
                        restore_or_focus_main_window();
                        break;
                    case TrayMenuAction::ToggleRunOnStartup: {
                        const std::wstring exe_path = get_current_exe_path();
                        if (set_run_on_startup(!startup_enabled, exe_path)) {
                            ::InvalidateRect(hwnd, nullptr, FALSE);
                        }
                        break;
                    }
                    case TrayMenuAction::Quit:
                        allow_quit_ = true;
                        ::DestroyWindow(hwnd);
                        break;
                    case TrayMenuAction::None:
                        break;
                }
            }
            return 0;
        }

        if (file_watcher_.is_running() && file_watcher_.notify_message() != 0 &&
            msg == file_watcher_.notify_message()) {
            ::SetTimer(hwnd, kFileWatcherDebounceTimerId, kDefaultFileWatcherDebounceMs, nullptr);
            return 0;
        }

        switch (msg) {
            case WM_CLOSE:
                if (!allow_quit_) {
                    if (!tray_controller_.is_active()) {
                        tray_controller_.on_taskbar_created();
                    }
                    if (tray_controller_.is_active()) {
                        // Close-to-tray: hide Main Window into Tray-Resident State (PRODUCT_SPEC.md §3.2).
                        layer_manager_.set_visible(false);
                        ::ShowWindow(hwnd, SW_HIDE);
                        return 0;
                    }
                }
                ::DestroyWindow(hwnd);
                return 0;

            case WM_TIMER:
                if (wparam == kFileWatcherDebounceTimerId) {
                    ::KillTimer(hwnd, kFileWatcherDebounceTimerId);
                    const auto dirty_keys = file_watcher_.drain_dirty_keys();
                    last_watcher_batch_count_ = dirty_keys.size();
                    if (!dirty_keys.empty()) {
                        ::InvalidateRect(hwnd, nullptr, FALSE);
                    }
                    return 0;
                }
                break;

            case WM_NCCALCSIZE:
                return handle_nc_calc_size(hwnd, wparam, lparam);

            case WM_NCHITTEST: {
                const bool zoomed = (::IsZoomed(hwnd) != FALSE);
                const Win98ChromeMetrics cm = win98_chrome_metrics(zoomed);
                ChromeHitConfig cfg{};
                cfg.resize_border_dip = kResizeBorderDip;
                cfg.caption_height_dip = cm.caption_height_dip;
                cfg.dpi_scale = get_window_dpi_scale(hwnd);
                cfg.maximized = zoomed;
                return handle_nc_hit_test(hwnd, lparam, cfg, interactive_rects_);
            }

            case WM_DPICHANGED: {
                if (lparam == 0) {
                    return 0;
                }
                const auto* suggested = reinterpret_cast<const RECT*>(lparam);
                const std::int64_t suggested_w =
                    static_cast<std::int64_t>(suggested->right) -
                    static_cast<std::int64_t>(suggested->left);
                const std::int64_t suggested_h =
                    static_cast<std::int64_t>(suggested->bottom) -
                    static_cast<std::int64_t>(suggested->top);
                if (suggested_w <= 0 || suggested_h <= 0 ||
                    suggested_w > static_cast<std::int64_t>(std::numeric_limits<int>::max()) ||
                    suggested_h > static_cast<std::int64_t>(std::numeric_limits<int>::max())) {
                    return 0;
                }
                const UINT new_dpi = HIWORD(wparam);
                const float new_scale =
                    (new_dpi != 0U) ? (static_cast<float>(new_dpi) / 96.0f)
                                    : get_window_dpi_scale(hwnd);
                // Rebuild fonts and titlebar icon BEFORE resizing so synchronous WM_SIZE paints
                // crisp new-DPI typography and icon on frame 1.
                rebuild_fonts(new_scale);
                reload_titlebar_icon(new_scale);
                handle_dpi_changed(hwnd, lparam);
                recompute_buttons();
                ::InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }

            case WM_WINDOWPOSCHANGING:
                layer_manager_.handle_window_pos_changing(reinterpret_cast<WINDOWPOS*>(lparam));
                return ::DefWindowProcW(hwnd, msg, wparam, lparam);

            case WM_GETMINMAXINFO: {
                auto* mmi = reinterpret_cast<MINMAXINFO*>(lparam);
                if (mmi != nullptr) {
                    const float scale = get_window_dpi_scale(hwnd);
                    mmi->ptMinTrackSize.x = dip_to_px(static_cast<float>(kMinWindowWidthDip), scale);
                    mmi->ptMinTrackSize.y = dip_to_px(static_cast<float>(kMinWindowHeightDip), scale);

                    HMONITOR mon = ::MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
                    MONITORINFO mi{};
                    mi.cbSize = sizeof(mi);
                    if (mon != nullptr && ::GetMonitorInfoW(mon, &mi) != FALSE) {
                        mmi->ptMaxPosition.x = mi.rcWork.left - mi.rcMonitor.left;
                        mmi->ptMaxPosition.y = mi.rcWork.top - mi.rcMonitor.top;
                        mmi->ptMaxSize.x = mi.rcWork.right - mi.rcWork.left;
                        mmi->ptMaxSize.y = mi.rcWork.bottom - mi.rcWork.top;
                    }
                }
                return 0;
            }

            case WM_SIZE:
                if (wparam == SIZE_MINIMIZED) {
                    return 0;
                }
                recompute_buttons();
                ::RedrawWindow(hwnd, nullptr, nullptr,
                               RDW_INVALIDATE | RDW_UPDATENOW | RDW_NOERASE);
                return 0;

            case WM_MOVE:
                return 0;

            case WM_EXITSIZEMOVE: {
                RECT cr{};
                if (back_bmp_ && ::GetClientRect(hwnd, &cr) != FALSE) {
                    const int cw = static_cast<int>(cr.right - cr.left);
                    const int ch = static_cast<int>(cr.bottom - cr.top);
                    if (back_width_ - cw > 256 || back_height_ - ch > 256) {
                        back_bmp_.reset();
                        back_width_ = 0;
                        back_height_ = 0;
                    }
                }
                ::InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }

            case WM_ACTIVATE:
                active_ = (LOWORD(wparam) != WA_INACTIVE);
                ::InvalidateRect(hwnd, nullptr, FALSE);
                return 0;

            case WM_KEYDOWN: {
                const bool ctrl = (::GetKeyState(VK_CONTROL) & 0x8000) != 0;
                const bool shift = (::GetKeyState(VK_SHIFT) & 0x8000) != 0;
                const bool is_repeat =
                    (static_cast<std::uintptr_t>(lparam) & (std::uintptr_t{1} << 30)) != 0;
                if (ctrl && shift && wparam == 'L' && !is_repeat) {
                    layer_manager_.cycle_mode();
                    recompute_buttons();
                    ::InvalidateRect(hwnd, nullptr, FALSE);
                    return 0;
                }
                break;
            }

            case WM_LBUTTONDOWN: {
                const int x = static_cast<int>(static_cast<short>(LOWORD(lparam)));
                const int y = static_cast<int>(static_cast<short>(HIWORD(lparam)));
                pressed_button_ = hit_button_index(x, y);
                if (pressed_button_ >= 0) {
                    ::SetCapture(hwnd);
                    ::InvalidateRect(hwnd, nullptr, FALSE);
                    return 0;
                }
                break;
            }

            case WM_LBUTTONUP: {
                if (pressed_button_ >= 0) {
                    const int x = static_cast<int>(static_cast<short>(LOWORD(lparam)));
                    const int y = static_cast<int>(static_cast<short>(HIWORD(lparam)));
                    const int idx = pressed_button_;
                    pressed_button_ = -1;
                    ::ReleaseCapture();
                    if (hit_button_index(x, y) == idx) {
                        trigger_button(buttons_[static_cast<std::size_t>(idx)].id);
                    } else {
                        ::InvalidateRect(hwnd, nullptr, FALSE);
                    }
                    return 0;
                }
                break;
            }

            case WM_CAPTURECHANGED:
                if (pressed_button_ >= 0) {
                    pressed_button_ = -1;
                    ::InvalidateRect(hwnd, nullptr, FALSE);
                }
                return 0;

            case WM_ERASEBKGND:
                return 1;

            case WM_PAINT: {
                PAINTSTRUCT ps{};
                HDC dc = ::BeginPaint(hwnd, &ps);
                paint_window(dc);
                ::EndPaint(hwnd, &ps);
                return 0;
            }

            case WM_DESTROY:
                ::KillTimer(hwnd, kFileWatcherDebounceTimerId);
                file_watcher_.stop();
                tray_controller_.shutdown();
                layer_manager_.set_visible(false);
                ::PostQuitMessage(0);
                return 0;

            default:
                break;
        }

        return ::DefWindowProcW(hwnd, msg, wparam, lparam);
    }

    HINSTANCE instance_ = nullptr;
    HWND hwnd_ = nullptr;
    HICON fallback_small_icon_ = nullptr;
    UniqueHIcon titlebar_icon_{};
    int titlebar_icon_px_ = 16;
    UINT taskbar_created_msg_ = 0;
    UINT single_instance_wakeup_msg_ = 0;
    bool active_ = true;
    bool allow_quit_ = false;
    int pressed_button_ = -1;
    std::size_t last_watcher_batch_count_ = 0;
    WindowLayerManager layer_manager_{nullptr, false};
    TrayController tray_controller_{};
    FileWatcher file_watcher_{};
    std::array<TitleButton, static_cast<std::size_t>(TitleButtonId::Count)> buttons_{};
    std::array<RectPx, static_cast<std::size_t>(TitleButtonId::Count)> interactive_rects_{};

    UniqueGdiObject<HBRUSH> brush_chrome_{};
    UniqueGdiObject<HBRUSH> brush_surface_{};
    UniqueGdiObject<HPEN> pen_highlight_{};
    UniqueGdiObject<HPEN> pen_face_{};
    UniqueGdiObject<HPEN> pen_shadow_{};
    UniqueGdiObject<HPEN> pen_dark_shadow_{};
    UniqueGdiObject<HFONT> font_ui_{};
    UniqueGdiObject<HFONT> font_body_{};
    UniqueMemoryDc back_dc_{};
    UniqueGdiObject<HBITMAP> back_bmp_{};
    int back_width_ = 0;
    int back_height_ = 0;
};

}  // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int nCmdShow) {
    SingleInstance single_instance{};
    if (!single_instance.acquire()) {
        single_instance.notify_existing_instance(kWindowClassName);
        return 0;
    }

    Stage2LiveShell shell{single_instance.wakeup_msg()};
    if (!shell.create(hInstance, nCmdShow)) {
        return 1;
    }

    MSG msg{};
    while (::GetMessageW(&msg, nullptr, 0, 0) > 0) {
        ::TranslateMessage(&msg);
        ::DispatchMessageW(&msg);
    }
    return static_cast<int>(msg.wParam);
}
