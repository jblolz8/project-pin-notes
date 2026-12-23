#include "core/LayoutModel.hpp"
#include "core/NoteTypes.hpp"
#include "platform/FileWatcher.hpp"
#include "platform/SingleInstance.hpp"
#include "platform/StartupRegistry.hpp"
#include "platform/TrayController.hpp"
#include "platform/Win32Handles.hpp"
#include "platform/WindowLayerManager.hpp"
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

namespace {

using namespace pin_notes::core;
using namespace pin_notes::platform;
using namespace pin_notes::ui;

constexpr wchar_t kWindowClassName[] = L"PinNotesStage2LiveShellClass";
constexpr int kTitleBarDip = 32;
constexpr int kResizeBorderDip = 6;
constexpr int kMinWindowWidthDip = 360;
constexpr int kMinWindowHeightDip = 240;
constexpr UINT_PTR kFileWatcherDebounceTimerId = 1;

// Classic Win98 100%-opaque palette tokens (PRODUCT_SPEC.md §2.1).
constexpr COLORREF kColorChrome = RGB(192, 192, 192);       // #C0C0C0
constexpr COLORREF kColorTitleActive = RGB(0, 0, 128);      // #000080
constexpr COLORREF kColorTitleInactive = RGB(128, 128, 128);
constexpr COLORREF kColorHighlight = RGB(255, 255, 255);    // #FFFFFF
constexpr COLORREF kColorShadow = RGB(128, 128, 128);       // #808080
constexpr COLORREF kColorDarkShadow = RGB(0, 0, 0);         // #000000
constexpr COLORREF kColorSurface = RGB(255, 255, 255);      // #FFFFFF
constexpr COLORREF kColorText = RGB(0, 0, 0);
constexpr COLORREF kColorTitleText = RGB(255, 255, 255);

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
                HPEN pen_hi, HPEN pen_sh, HPEN pen_dark) noexcept {
    if (rc.right - rc.left < 2 || rc.bottom - rc.top < 2) {
        return;
    }

    HGDIOBJ old_pen = ::SelectObject(dc, sunken ? pen_dark : pen_hi);
    ::MoveToEx(dc, rc.left, rc.bottom - 1, nullptr);
    ::LineTo(dc, rc.left, rc.top);
    ::LineTo(dc, rc.right - 1, rc.top);

    ::SelectObject(dc, sunken ? pen_hi : pen_dark);
    ::MoveToEx(dc, rc.right - 1, rc.top, nullptr);
    ::LineTo(dc, rc.right - 1, rc.bottom - 1);
    ::LineTo(dc, rc.left - 1, rc.bottom - 1);

    if (rc.right - rc.left >= 4 && rc.bottom - rc.top >= 4) {
        ::SelectObject(dc, sunken ? pen_sh : pen_hi);
        ::MoveToEx(dc, rc.left + 1, rc.bottom - 2, nullptr);
        ::LineTo(dc, rc.left + 1, rc.top + 1);
        ::LineTo(dc, rc.right - 2, rc.top + 1);

        ::SelectObject(dc, sunken ? pen_hi : pen_sh);
        ::MoveToEx(dc, rc.right - 2, rc.top + 1, nullptr);
        ::LineTo(dc, rc.right - 2, rc.bottom - 2);
        ::LineTo(dc, rc.left, rc.bottom - 2);
    }

    ::SelectObject(dc, old_pen);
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
          brush_title_active_(::CreateSolidBrush(kColorTitleActive)),
          brush_title_inactive_(::CreateSolidBrush(kColorTitleInactive)),
          brush_surface_(::CreateSolidBrush(kColorSurface)),
          pen_highlight_(::CreatePen(PS_SOLID, 1, kColorHighlight)),
          pen_shadow_(::CreatePen(PS_SOLID, 1, kColorShadow)),
          pen_dark_shadow_(::CreatePen(PS_SOLID, 1, kColorDarkShadow)) {}

    bool create(HINSTANCE instance, int cmd_show) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.style = CS_HREDRAW | CS_VREDRAW;
        wc.lpfnWndProc = &Stage2LiveShell::static_wnd_proc;
        wc.hInstance = instance;
        wc.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
        wc.hIcon = ::LoadIconW(nullptr, IDI_APPLICATION);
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

        layer_manager_.set_hwnd(hwnd_);
        tray_controller_.init(hwnd_, kDefaultTrayCallbackMessage, wc.hIcon, L"Pin Notes");
        file_watcher_.start(hwnd_, kDefaultFileWatcherNotifyMessage);
        rebuild_fonts();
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

    void rebuild_fonts() {
        const float scale = get_window_dpi_scale(hwnd_);
        const int ui_height = -std::max(12, dip_to_px(13.0f, scale));
        const int body_height = -std::max(16, dip_to_px(16.0f, scale));

        font_ui_.reset(::CreateFontW(
            ui_height, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
            DEFAULT_PITCH | FF_SWISS, L"Segoe UI"));
        font_body_.reset(::CreateFontW(
            body_height, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
            FIXED_PITCH | FF_MODERN, L"Consolas"));
    }

    void recompute_buttons() {
        RECT cr{};
        if (hwnd_ == nullptr || ::GetClientRect(hwnd_, &cr) == FALSE) {
            return;
        }

        const float scale = get_window_dpi_scale(hwnd_);
        const int width = static_cast<int>(cr.right - cr.left);
        const int title_h = dip_to_px(static_cast<float>(kTitleBarDip), scale);
        const int pad = std::max(2, dip_to_px(4.0f, scale));
        const int btn_h = std::max(16, title_h - pad * 2);
        const int sys_w = std::max(20, dip_to_px(24.0f, scale));
        const int mode_w = std::max(54, dip_to_px(64.0f, scale));
        const int gap = std::max(2, dip_to_px(3.0f, scale));
        const int y = (title_h - btn_h) / 2;

        int cursor_x = width - pad;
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
        const bool zoomed = (hwnd_ != nullptr && ::IsZoomed(hwnd_) != FALSE);

        place_right(TitleButtonId::Close, sys_w, L"X", false);
        place_right(TitleButtonId::Maximize, sys_w, zoomed ? L"\u25A3" : L"\u25A1", false);
        place_right(TitleButtonId::Minimize, sys_w, L"_", false);

        cursor_x -= dip_to_px(8.0f, scale);
        place_right(TitleButtonId::LayerDesktop, mode_w + dip_to_px(8.0f, scale), L"Desktop",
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
        if (back_dc_ && (!back_bmp_ || back_width_ != width || back_height_ != height)) {
            back_bmp_.reset(::CreateCompatibleBitmap(target_dc, width, height));
            back_width_ = back_bmp_ ? width : 0;
            back_height_ = back_bmp_ ? height : 0;
        }
        HDC dc = target_dc;
        HGDIOBJ old_bmp = nullptr;
        if (back_dc_ && back_bmp_) {
            dc = back_dc_.get();
            old_bmp = ::SelectObject(dc, back_bmp_.get());
        }

        const float scale = get_window_dpi_scale(hwnd_);
        const SizeDip client_dip{
            static_cast<float>(width) / scale,
            static_cast<float>(height) / scale,
        };
        const MainWindowLayout layout =
            compute_main_layout(client_dip, NoteFormat::Markdown, ChaptersVisibility::Expanded);

        // 1. Base Win98 chrome fill.
        ::FillRect(dc, &cr, brush_chrome_.get());

        // 2. Title bar.
        const RECT title_rc = to_win_rect(layout.title_bar, scale);
        ::FillRect(dc, &title_rc, active_ ? brush_title_active_.get() : brush_title_inactive_.get());

        HGDIOBJ old_font = ::SelectObject(dc, font_ui_.get());
        ::SetBkMode(dc, TRANSPARENT);
        ::SetTextColor(dc, kColorTitleText);
        RECT title_text_rc = title_rc;
        title_text_rc.left += dip_to_px(10.0f, scale);
        title_text_rc.right = std::max<LONG>(
            title_text_rc.left,
            static_cast<LONG>(buttons_[static_cast<std::size_t>(TitleButtonId::LayerNormal)].rect.x -
                              dip_to_px(8.0f, scale)));
        ::DrawTextW(dc, L"Pin Notes — Stage 2 Live Shell", -1, &title_text_rc,
                    DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

        // 3. Interactive title bar buttons.
        ::SetTextColor(dc, kColorText);
        for (std::size_t i = 0; i < buttons_.size(); ++i) {
            const TitleButton& btn = buttons_[i];
            const RECT brc = to_win_rect(btn.rect);
            const bool is_pressed = (pressed_button_ == static_cast<int>(i)) || btn.active;
            ::FillRect(dc, &brc, brush_chrome_.get());
            draw_bevel(dc, brc, is_pressed,
                       pen_highlight_.get(), pen_shadow_.get(), pen_dark_shadow_.get());
            RECT label_rc = brc;
            if (is_pressed) {
                ::OffsetRect(&label_rc, 1, 1);
            }
            ::DrawTextW(dc, btn.label, -1, &label_rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }

        // 4. 3-panel Win98 chrome regions from core::compute_main_layout.
        if (layout.show_left_panel) {
            const RECT left_rc = to_win_rect(layout.left_panel, scale);
            ::FillRect(dc, &left_rc, brush_chrome_.get());
            draw_bevel(dc, left_rc, true,
                       pen_highlight_.get(), pen_shadow_.get(), pen_dark_shadow_.get());
            RECT pad_rc = left_rc;
            ::InflateRect(&pad_rc, -dip_to_px(10.0f, scale), -dip_to_px(10.0f, scale));
            ::DrawTextW(dc, L"Left Panel\n(LayoutModel)\n\nStage 2 Shell", -1, &pad_rc,
                        DT_LEFT | DT_TOP | DT_WORDBREAK);
        }

        const RECT mid_rc = to_win_rect(layout.middle_panel, scale);
        ::FillRect(dc, &mid_rc, brush_surface_.get());
        draw_bevel(dc, mid_rc, true,
                   pen_highlight_.get(), pen_shadow_.get(), pen_dark_shadow_.get());

        if (layout.show_chapters_panel) {
            const RECT chap_rc = to_win_rect(layout.chapters_panel, scale);
            ::FillRect(dc, &chap_rc, brush_chrome_.get());
            draw_bevel(dc, chap_rc, true,
                       pen_highlight_.get(), pen_shadow_.get(), pen_dark_shadow_.get());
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

        // 6. Outer Win98 window bevel when not maximized.
        if (::IsZoomed(hwnd_) == FALSE) {
            draw_bevel(dc, cr, false,
                       pen_highlight_.get(), pen_shadow_.get(), pen_dark_shadow_.get());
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
                               SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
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
                ChromeHitConfig cfg{};
                cfg.resize_border_dip = kResizeBorderDip;
                cfg.caption_height_dip = kTitleBarDip;
                cfg.dpi_scale = get_window_dpi_scale(hwnd);
                cfg.maximized = (::IsZoomed(hwnd) != FALSE);
                return handle_nc_hit_test(hwnd, lparam, cfg, interactive_rects_);
            }

            case WM_DPICHANGED:
                handle_dpi_changed(hwnd, lparam);
                rebuild_fonts();
                recompute_buttons();
                ::InvalidateRect(hwnd, nullptr, FALSE);
                return 0;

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
                recompute_buttons();
                ::InvalidateRect(hwnd, nullptr, FALSE);
                return 0;

            case WM_MOVE:
                ::InvalidateRect(hwnd, nullptr, FALSE);
                return 0;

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

    HWND hwnd_ = nullptr;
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
    UniqueGdiObject<HBRUSH> brush_title_active_{};
    UniqueGdiObject<HBRUSH> brush_title_inactive_{};
    UniqueGdiObject<HBRUSH> brush_surface_{};
    UniqueGdiObject<HPEN> pen_highlight_{};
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
