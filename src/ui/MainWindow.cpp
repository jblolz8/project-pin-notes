#include "ui/MainWindow.hpp"

#include "core/SearchEngine.hpp"
#include "core/TextUtils.hpp"
#include "platform/Utf8Win32.hpp"
#include "resource.h"
#include "ui/AppCoordinator.hpp"
#include "ui/BorderlessChrome.hpp"
#include "ui/MarkdownRenderer.hpp"
#include "ui/NoteDialogActions.hpp"

#include <commdlg.h>
#include <shellapi.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_map>
#include <utility>

namespace pin_notes::ui {

namespace {

constexpr int kResizeBorderDip = 6;
constexpr int kMinWindowWidthDip = 480;
constexpr int kMinWindowHeightDip = 320;
constexpr float kLeftHeaderHeightDip = 28.0f;
constexpr float kSearchBarHeightDip = 26.0f;
constexpr float kListSectionHeaderDip = 24.0f;
constexpr float kListRowHeightDip = 22.0f;

struct LeftListMetrics {
    int sec_h = 18;
    int row_h = 18;
};

LeftListMetrics compute_left_list_metrics(float scale) noexcept {
    return LeftListMetrics{
        std::max(18, dip_to_px(kListSectionHeaderDip, scale)),
        std::max(18, dip_to_px(kListRowHeightDip, scale)),
    };
}

// Menu command IDs.
constexpr UINT kCmdFileNewTemp = 2001;
constexpr UINT kCmdFileOpen = 2002;
constexpr UINT kCmdFileSave = 2003;
constexpr UINT kCmdFileSaveAs = 2004;
constexpr UINT kCmdFileRunOnStartup = 2005;
constexpr UINT kCmdFileQuit = 2006;

constexpr UINT kCmdCtxOpenWindow = 2101;
constexpr UINT kCmdCtxRename = 2102;
constexpr UINT kCmdCtxSave = 2103;
constexpr UINT kCmdCtxSaveAs = 2104;
constexpr UINT kCmdCtxDelete = 2105;
constexpr UINT kCmdCtxClose = 2106;
constexpr UINT kCmdCtxSetDisplayName = 2107;
constexpr UINT kCmdCtxLockViewOnly = 2108;
constexpr UINT kCmdCtxLockReadOnly = 2109;

constexpr UINT kCmdViewFontSizeBase = 2200;  // 2200..2205 for {12, 13, 14, 16, 18, 20}

std::wstring build_main_window_caption(const core::NoteRecord* active_rec) {
    std::wstring caption = L"Pin Notes";
    if (active_rec != nullptr) {
        if (auto conv = platform::utf8_to_wide(core::format_note_full_display_title(*active_rec));
            conv.has_value() && !conv->empty()) {
            caption += L" \u2014 ";
            caption += *conv;
        }
    }
    return caption;
}

bool contains_px(const core::RectPx& r, int x, int y) noexcept {
    return r.width > 0 && r.height > 0 && x >= r.x && x < r.x + r.width &&
           y >= r.y && y < r.y + r.height;
}

bool pt_in_rect(const RECT& rc, int x, int y) noexcept {
    return rc.right > rc.left && rc.bottom > rc.top &&
           x >= rc.left && x < rc.right && y >= rc.top && y < rc.bottom;
}

bool is_empty_rect(const RECT& rc) noexcept {
    return rc.right <= rc.left || rc.bottom <= rc.top;
}

bool has_supported_note_extension(std::wstring_view path) noexcept {
    const std::size_t dot = path.find_last_of(L'.');
    const std::size_t sep = path.find_last_of(L"\\/");
    if (dot == std::wstring_view::npos || (sep != std::wstring_view::npos && dot < sep)) {
        return false;
    }
    const std::wstring_view ext = path.substr(dot);
    auto ieq = [](std::wstring_view a, std::wstring_view b) noexcept {
        if (a.size() != b.size()) {
            return false;
        }
        for (std::size_t i = 0; i < a.size(); ++i) {
            const wchar_t ca = (a[i] >= L'A' && a[i] <= L'Z') ? static_cast<wchar_t>(a[i] + 32) : a[i];
            const wchar_t cb = (b[i] >= L'A' && b[i] <= L'Z') ? static_cast<wchar_t>(b[i] + 32) : b[i];
            if (ca != cb) {
                return false;
            }
        }
        return true;
    };
    return ieq(ext, L".md") || ieq(ext, L".txt");
}

struct ScopedDropFinish {
    HDROP hdrop = nullptr;
    explicit ScopedDropFinish(HDROP d) noexcept : hdrop(d) {}
    ~ScopedDropFinish() noexcept {
        if (hdrop != nullptr) {
            ::DragFinish(hdrop);
        }
    }
    ScopedDropFinish(const ScopedDropFinish&) = delete;
    ScopedDropFinish& operator=(const ScopedDropFinish&) = delete;
};

}  // namespace

MainWindow::MainWindow(AppCoordinator& coordinator)
    : coordinator_(coordinator),
      taskbar_created_msg_(::RegisterWindowMessageW(L"TaskbarCreated")) {
    rebuild_gdi_resources(1.0f);
}

MainWindow::~MainWindow() noexcept {
    destroy();
}

bool MainWindow::create(HINSTANCE instance,
                        UINT single_instance_wakeup_msg,
                        bool show_window,
                        int cmd_show) {
    destroy();
    instance_ = (instance != nullptr) ? instance : ::GetModuleHandleW(nullptr);
    single_instance_wakeup_msg_ = single_instance_wakeup_msg;
    allow_quit_ = false;
    quit_state_cached_ = false;

    HICON class_big = static_cast<HICON>(::LoadImageW(
        instance_, MAKEINTRESOURCEW(IDI_PIN_NOTES), IMAGE_ICON,
        ::GetSystemMetrics(SM_CXICON), ::GetSystemMetrics(SM_CYICON),
        LR_DEFAULTCOLOR | LR_SHARED));
    if (class_big == nullptr) {
        class_big = ::LoadIconW(nullptr, IDI_APPLICATION);
    }

    HICON class_small = static_cast<HICON>(::LoadImageW(
        instance_, MAKEINTRESOURCEW(IDI_PIN_NOTES), IMAGE_ICON,
        ::GetSystemMetrics(SM_CXSMICON), ::GetSystemMetrics(SM_CYSMICON),
        LR_DEFAULTCOLOR | LR_SHARED));
    if (class_small == nullptr) {
        class_small = class_big;
    }
    fallback_small_icon_ = class_small;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    wc.lpfnWndProc = &MainWindow::static_wnd_proc;
    wc.hInstance = instance_;
    wc.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = class_big;
    wc.hIconSm = class_small;
    wc.hbrBackground = nullptr;
    wc.lpszClassName = kWindowClassName;

    if (::RegisterClassExW(&wc) == 0 && ::GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return false;
    }

    const core::MainWindowState& saved = coordinator_.loaded_main_window_state();
    left_panel_collapsed_ = saved.left_panel_collapsed;
    left_panel_width_dip_ = core::clamp_left_panel_width_dip(saved.left_panel_width_dip);
    chapters_panel_width_dip_ =
        core::clamp_chapters_panel_width_dip(saved.chapters_panel_width_dip);
    dragging_splitter_ = SplitterDragKind::None;
    splitter_drag_chapters_was_shown_ = false;
    note_drag_ = NoteDragState{};
    suppress_next_rbutton_up_ = false;
    const int init_w = std::max(kMinWindowWidthDip, saved.bounds.width);
    const int init_h = std::max(kMinWindowHeightDip, saved.bounds.height);
    const int init_x = saved.bounds.x;
    const int init_y = saved.bounds.y;

    const DWORD style = WS_POPUP | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_SYSMENU |
                        WS_CLIPCHILDREN;
    hwnd_ = ::CreateWindowExW(0, kWindowClassName, L"Pin Notes", style, init_x, init_y, init_w,
                              init_h, nullptr, nullptr, instance_, this);
    if (hwnd_ == nullptr) {
        return false;
    }
    coordinator_.register_main_window(this);

    ::SendMessageW(hwnd_, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(class_big));
    ::SendMessageW(hwnd_, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(class_small));
    ::DragAcceptFiles(hwnd_, TRUE);

    const float initial_scale = get_window_dpi_scale(hwnd_);
    rebuild_gdi_resources(initial_scale);
    reload_titlebar_icon(initial_scale);
    ensure_dc_render_target();

    // Subclassed Search Bar control.
    if (!search_bar_.create(hwnd_, instance_, &coordinator_.theme(), initial_scale,
                            kSearchEditControlId)) {
        destroy();
        return false;
    }
    if (font_ui_) {
        search_bar_.set_font(font_ui_.get());
    }
    SearchBarCallbacks search_cbs{};
    search_cbs.on_query_changed = [this](std::string query_utf8) {
        cancel_note_drag();
        info_tip_.hide();
        search_query_utf8_ = std::move(query_utf8);
        left_scroll_y_px_ = 0;
        refresh_filtered_lists();
        if (hwnd_ != nullptr) {
            ::InvalidateRect(hwnd_, nullptr, FALSE);
        }
    };
    search_cbs.on_navigate = [this](int delta) { navigate_filtered_notes(delta); };
    search_cbs.on_activate_selected = [this]() { focus_active_note(); };
    search_cbs.on_escape_to_note = [this]() { focus_active_note(); };
    search_bar_.set_callbacks(std::move(search_cbs));

    (void)info_tip_.create(instance_, &coordinator_.font_loader(), &coordinator_.theme());

    // Embedded shared NotePaneView.
    if (!note_pane_.create(hwnd_, coordinator_.dwrite_factory(), &coordinator_.font_loader(),
                           &coordinator_.theme(), initial_scale, kEditorControlId)) {
        destroy();
        return false;
    }

    NotePaneCallbacks pane_cbs{};
    pane_cbs.on_edit_body = [this](core::NoteId id, std::string body) {
        return coordinator_.edit_note_body(id, std::move(body));
    };
    pane_cbs.on_toggle_checkbox = [this](core::NoteId id, std::uint64_t expected_rev,
                                         std::size_t mark_offset) {
        (void)coordinator_.toggle_checkbox(id, expected_rev, mark_offset);
    };
    pane_cbs.on_reload_from_disk = [this](core::NoteId id) {
        (void)coordinator_.reload_note_from_disk(id);
    };
    pane_cbs.on_keep_local_edits = [this](core::NoteId id) {
        (void)coordinator_.keep_local_edits(id);
    };
    pane_cbs.on_open_hyperlink = [this](std::string_view href) {
        (void)coordinator_.open_hyperlink(href);
    };
    pane_cbs.on_layout_changed = [this]() {
        if (hwnd_ != nullptr) {
            recompute_layout(true);
            ::InvalidateRect(hwnd_, nullptr, FALSE);
        }
    };
    pane_cbs.on_toggle_left_panel = [this]() { toggle_left_panel(); };
    note_pane_.set_callbacks(std::move(pane_cbs));
    note_pane_.set_chapters_collapsed(saved.chapters_collapsed);

    // Subscribe to NoteStore mutations.
    store_sub_id_ = coordinator_.store().subscribe([this](const core::NoteEvent& ev) {
        handle_store_event(ev);
    });

    // Bind initial active note & lists.
    refresh_filtered_lists();
    if (coordinator_.active_note_id() != core::kInvalidNoteId) {
        note_pane_.bind_note(coordinator_.store(), coordinator_.active_note_id());
    } else if (!coordinator_.store().notes().empty()) {
        coordinator_.set_active_note_id(coordinator_.store().notes().front().id);
        note_pane_.bind_note(coordinator_.store(), coordinator_.active_note_id());
    }
    update_window_title();

    layer_manager_.set_hwnd(hwnd_);
    if (coordinator_.tray_enabled()) {
        (void)coordinator_.tray_controller().init(
            hwnd_, platform::kDefaultTrayCallbackMessage, class_small, L"Pin Notes");
    }

    refresh_watcher_banner();
    layer_manager_.set_visible(false);
    (void)layer_manager_.apply_mode(saved.layer);
    recompute_layout(false);
    if (show_window) {
        const bool desktop_no_activate =
            (saved.layer == core::LayerMode::DesktopPinned) &&
            (cmd_show == SW_SHOWNORMAL || cmd_show == SW_SHOW || cmd_show == SW_SHOWDEFAULT);
        ::ShowWindow(hwnd_, desktop_no_activate ? SW_SHOWNOACTIVATE : cmd_show);
        active_ = !desktop_no_activate && (::GetForegroundWindow() == hwnd_);
        ::UpdateWindow(hwnd_);
        layer_manager_.set_visible(::IsWindowVisible(hwnd_) != FALSE);
        if (saved.layer == core::LayerMode::DesktopPinned && layer_manager_.desktop_attached()) {
            ::SetWindowPos(hwnd_, HWND_BOTTOM, 0, 0, 0, 0,
                           SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        }
        ::InvalidateRect(hwnd_, nullptr, FALSE);
    }

    return true;
}

void MainWindow::destroy() noexcept {
    coordinator_.unregister_main_window(this);
    if (store_sub_id_ != core::kInvalidSubscriptionId) {
        coordinator_.store().unsubscribe(store_sub_id_);
        store_sub_id_ = core::kInvalidSubscriptionId;
    }
    commit_inline_rename(false);
    suppress_next_rbutton_up_ = false;
    cancel_note_drag();
    abort_splitter_drag_state();
    info_tip_.destroy();
    tracking_mouse_leave_ = false;
    note_pane_.destroy();
    search_bar_.destroy();
    if (hwnd_ != nullptr && ::IsWindow(hwnd_) != FALSE) {
        allow_quit_ = true;
        ::DestroyWindow(hwnd_);
    }
    hwnd_ = nullptr;
    dc_rt_.reset();
    release_back_buffer();
}

void MainWindow::rebuild_gdi_resources(float dpi_scale) noexcept {
    const float scale = (std::isfinite(dpi_scale) && dpi_scale > 0.0f) ? dpi_scale : 1.0f;
    const ThemePalette& pal = coordinator_.theme().palette;

    brush_chrome_.reset(::CreateSolidBrush(pal.chrome_face));
    brush_surface_.reset(::CreateSolidBrush(pal.surface));
    brush_list_bg_.reset(::CreateSolidBrush(pal.list_bg));
    brush_sel_bg_.reset(::CreateSolidBrush(pal.selection_bg));
    pen_hi_.reset(::CreatePen(PS_SOLID, 1, pal.highlight));
    pen_face_.reset(::CreatePen(PS_SOLID, 1, pal.chrome_face));
    pen_sh_.reset(::CreatePen(PS_SOLID, 1, pal.shadow));
    pen_dark_.reset(::CreatePen(PS_SOLID, 1, pal.dark_shadow));
    pen_frame_dark_.reset(::CreatePen(PS_SOLID, 1, pal.frame_outer_shadow));

    const float ui_dip = coordinator_.theme().typography.ui_chrome_dip;
    auto new_font_ui =
        coordinator_.font_loader().create_gdi_font(false, ui_dip, scale, FW_MEDIUM, false);
    if (new_font_ui) {
        search_bar_.set_font(new_font_ui.get());
        if (rename_edit_ != nullptr && ::IsWindow(rename_edit_) != FALSE) {
            ::SendMessageW(rename_edit_, WM_SETFONT,
                           reinterpret_cast<WPARAM>(new_font_ui.get()), TRUE);
        }
        font_ui_ = std::move(new_font_ui);
    }
    auto new_font_ui_bold =
        coordinator_.font_loader().create_gdi_font(false, ui_dip, scale, FW_BOLD, false);
    if (new_font_ui_bold) {
        font_ui_bold_ = std::move(new_font_ui_bold);
    }
}

void MainWindow::reload_titlebar_icon(float dpi_scale) noexcept {
    const float scale = (std::isfinite(dpi_scale) && dpi_scale > 0.0f) ? dpi_scale : 1.0f;
    titlebar_icon_px_ = std::max(16, dip_to_px(16.0f, scale));
    HICON loaded = static_cast<HICON>(::LoadImageW(
        instance_, MAKEINTRESOURCEW(IDI_PIN_NOTES), IMAGE_ICON,
        titlebar_icon_px_, titlebar_icon_px_, LR_DEFAULTCOLOR));
    titlebar_icon_.reset(loaded);
}

void MainWindow::ensure_dc_render_target() noexcept {
    if (!dc_rt_ && coordinator_.d2d_factory() != nullptr) {
        dc_rt_ = create_dc_render_target(coordinator_.d2d_factory());
    }
}

bool MainWindow::ensure_back_buffer(HDC ref_dc, int width, int height) noexcept {
    if (width <= 0 || height <= 0) {
        return false;
    }
    if (!back_dc_) {
        back_dc_.reset(::CreateCompatibleDC(ref_dc));
        if (!back_dc_) {
            return false;
        }
    }
    if (back_dib_ && width <= back_width_ && height <= back_height_) {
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

void MainWindow::release_back_buffer() noexcept {
    if (back_dc_ && back_old_bmp_ != nullptr) {
        ::SelectObject(back_dc_.get(), back_old_bmp_);
        back_old_bmp_ = nullptr;
    }
    back_dib_.reset();
    back_dc_.reset();
    back_width_ = 0;
    back_height_ = 0;
}

void MainWindow::recompute_layout(bool defer_children, bool rebuild_view_layout) {
    RECT cr{};
    if (hwnd_ == nullptr || ::GetClientRect(hwnd_, &cr) == FALSE) {
        return;
    }
    const int width = static_cast<int>(cr.right - cr.left);
    const int height = static_cast<int>(cr.bottom - cr.top);
    if (width <= 0 || height <= 0) {
        return;
    }

    const float scale = get_window_dpi_scale(hwnd_);
    const bool zoomed = (::IsZoomed(hwnd_) != FALSE);
    const core::SizeDip client_dip{
        static_cast<float>(width) / scale,
        static_cast<float>(height) / scale,
    };

    const core::NoteFormat fmt = note_pane_.effective_format(coordinator_.store());
    const core::ChaptersVisibility chap_vis = note_pane_.chapters_collapsed()
                                                  ? core::ChaptersVisibility::Collapsed
                                                  : core::ChaptersVisibility::Expanded;
    core::MainWindowLayout layout = compute_win98_main_layout(
        client_dip, fmt, chap_vis, zoomed, left_panel_collapsed_,
        static_cast<float>(left_panel_width_dip_), static_cast<float>(chapters_panel_width_dip_));

    if ((dragging_splitter_ == SplitterDragKind::Left && !layout.show_left_panel) ||
        (dragging_splitter_ == SplitterDragKind::Chapters && !layout.show_chapters_panel)) {
        abort_splitter_drag_state();
        rebuild_view_layout = true;
        layout = compute_win98_main_layout(
            client_dip, fmt, chap_vis, zoomed, left_panel_collapsed_,
            static_cast<float>(left_panel_width_dip_),
            static_cast<float>(chapters_panel_width_dip_));
    }

    // Title bar buttons (eXperience11 Classic: uniform 16x14 icon buttons).
    caption_buttons_ = compute_win98_caption_buttons(
        layout.title_bar, core::SizePx{width, height}, scale, zoomed, kResizeBorderDip,
        layer_manager_.requested_layer());
    for (std::size_t i = 0; i < caption_buttons_.size(); ++i) {
        interactive_caption_rects_[i] = caption_buttons_[i].rect;
    }

    // Left Panel & Splitter hit-test layout (clamped clear of adjacent 2px inner panel wells).
    const RECT left_panel_rect_px =
        layout.show_left_panel ? to_win_rect(layout.left_panel, scale) : RECT{};
    const RECT middle_panel_rect_px = to_win_rect(layout.middle_panel, scale);
    const RECT chapters_panel_rect_px =
        layout.show_chapters_panel ? to_win_rect(layout.chapters_panel, scale) : RECT{};

    show_left_panel_ = layout.show_left_panel;
    show_chapters_panel_ = layout.show_chapters_panel;
    left_splitter_hit_px_ =
        layout.show_left_panel
            ? compute_splitter_hit_rect_px(
                  layout.left_splitter, scale,
                  std::max<int>(0, static_cast<int>(left_panel_rect_px.right) - 2),
                  std::min<int>(width, static_cast<int>(middle_panel_rect_px.left) + 2))
            : RECT{};
    chapters_splitter_hit_px_ =
        layout.show_chapters_panel
            ? compute_splitter_hit_rect_px(
                  layout.chapters_splitter, scale,
                  std::max<int>(0, static_cast<int>(middle_panel_rect_px.right) - 2),
                  std::min<int>(width, static_cast<int>(chapters_panel_rect_px.left) + 2))
            : RECT{};
    note_pane_.set_left_panel_visible(layout.show_left_panel);
    if (layout.show_left_panel) {
        left_panel_px_ = left_panel_rect_px;
        RECT inner = left_panel_px_;
        ::InflateRect(&inner, -2, -2);
        const int lh_h = dip_to_px(kLeftHeaderHeightDip, scale);
        left_header_px_ = RECT{inner.left, inner.top, inner.right,
                               std::min<LONG>(inner.bottom, inner.top + lh_h)};

        const int fpad = std::max(2, dip_to_px(3.0f, scale));
        const int fb_h = std::max(14, static_cast<int>(left_header_px_.bottom - left_header_px_.top) - fpad * 2);
        const int file_w = dip_to_px(38.0f, scale);
        const int view_w = dip_to_px(40.0f, scale);
        const int btn_gap = std::max(2, dip_to_px(3.0f, scale));
        btn_file_px_ = RECT{left_header_px_.left + fpad, left_header_px_.top + fpad,
                            std::min<LONG>(left_header_px_.right, left_header_px_.left + fpad + file_w),
                            left_header_px_.top + fpad + fb_h};
        const int view_left = static_cast<int>(btn_file_px_.right) + btn_gap;
        if (view_left < left_header_px_.right) {
            btn_view_px_ = RECT{view_left, left_header_px_.top + fpad,
                                std::min<LONG>(left_header_px_.right, view_left + view_w),
                                left_header_px_.top + fpad + fb_h};
        } else {
            btn_view_px_ = RECT{};
        }

        const int sp_pad = dip_to_px(4.0f, scale);
        const int search_h = dip_to_px(kSearchBarHeightDip, scale);
        search_well_px_ = RECT{inner.left + sp_pad, left_header_px_.bottom + sp_pad,
                               inner.right - sp_pad,
                               std::min<LONG>(inner.bottom, left_header_px_.bottom + sp_pad + search_h)};

        left_list_px_ = RECT{inner.left, std::min<LONG>(inner.bottom, search_well_px_.bottom + sp_pad),
                             inner.right, inner.bottom};
    } else {
        cancel_note_drag();
        if (rename_edit_ != nullptr) {
            commit_inline_rename(true);
        }
        if (search_bar_.edit_hwnd() != nullptr && ::GetFocus() == search_bar_.edit_hwnd()) {
            focus_active_note();
        }
        left_panel_px_ = RECT{};
        left_header_px_ = RECT{};
        btn_file_px_ = RECT{};
        btn_view_px_ = RECT{};
        search_well_px_ = RECT{};
        left_list_px_ = RECT{};
    }

    recompute_left_panel_layout(scale);

    // Batch-reposition child HWNDs (Search EDIT + NoteEditorHost) via DeferWindowPos.
    HDWP hdwp = defer_children ? ::BeginDeferWindowPos(2) : nullptr;
    hdwp = search_bar_.update_layout(search_well_px_,
                                     layout.show_left_panel && !is_empty_rect(search_well_px_),
                                     scale, hdwp);

    hdwp = note_pane_.update_layout(coordinator_.store(), layout.middle_panel,
                                    layout.chapters_panel, layout.show_chapters_panel, scale, hdwp,
                                    rebuild_view_layout);
    note_pane_.commit_deferred_layout(hdwp);
}

void MainWindow::recompute_left_panel_layout(float scale) {
    list_row_hits_.clear();
    temp_hdr_px_ = RECT{};
    open_hdr_px_ = RECT{};
    btn_new_temp_draw_px_ = RECT{};
    btn_new_temp_px_ = RECT{};

    if (!show_left_panel_ || is_empty_rect(left_list_px_)) {
        left_content_height_px_ = 0;
        left_scroll_y_px_ = 0;
        return;
    }

    const LeftListMetrics metrics = compute_left_list_metrics(scale);
    const int sec_h = metrics.sec_h;
    const int row_h = metrics.row_h;
    const std::size_t temp_slots = std::max<std::size_t>(1u, filtered_temp_ids_.size());
    const std::size_t opened_slots = std::max<std::size_t>(1u, filtered_opened_ids_.size());

    const std::int64_t total_h =
        static_cast<std::int64_t>(sec_h) * 2 +
        static_cast<std::int64_t>(temp_slots + opened_slots) * static_cast<std::int64_t>(row_h);
    left_content_height_px_ = static_cast<int>(
        std::min<std::int64_t>(total_h, static_cast<std::int64_t>(std::numeric_limits<int>::max())));

    const int list_h = static_cast<int>(left_list_px_.bottom - left_list_px_.top);
    const int max_scroll = std::max(0, left_content_height_px_ - list_h);
    left_scroll_y_px_ = std::clamp(left_scroll_y_px_, 0, max_scroll);

    int y = left_list_px_.top - left_scroll_y_px_;
    temp_hdr_px_ = RECT{left_list_px_.left, y, left_list_px_.right, y + sec_h};
    const int new_w = dip_to_px(48.0f, scale);
    btn_new_temp_draw_px_ = RECT{std::max<LONG>(temp_hdr_px_.left, temp_hdr_px_.right - new_w - 3),
                                 temp_hdr_px_.top + 2, temp_hdr_px_.right - 3, temp_hdr_px_.bottom - 2};
    if (::IntersectRect(&btn_new_temp_px_, &btn_new_temp_draw_px_, &left_list_px_) == FALSE) {
        btn_new_temp_px_ = RECT{};
    }
    y += sec_h;

    auto collect_rows = [&](const std::vector<core::NoteId>& ids, bool is_temp) {
        if (ids.empty()) {
            y += row_h;
            return;
        }
        for (std::size_t idx = 0; idx < ids.size(); ++idx) {
            const core::NoteId id = ids[idx];
            const RECT rrc{left_list_px_.left, y, left_list_px_.right, y + row_h};
            RECT clipped{};
            if (::IntersectRect(&clipped, &rrc, &left_list_px_) != FALSE) {
                list_row_hits_.push_back(ListRowHit{id, clipped, is_temp, idx});
            }
            y += row_h;
        }
    };

    collect_rows(filtered_temp_ids_, true);
    open_hdr_px_ = RECT{left_list_px_.left, y, left_list_px_.right, y + sec_h};
    y += sec_h;
    collect_rows(filtered_opened_ids_, false);
}

void MainWindow::refresh_filtered_lists() {
    const auto& all_notes = coordinator_.store().notes();
    filtered_note_ids_ = core::search_notes(all_notes, search_query_utf8_);

    filtered_temp_ids_.clear();
    filtered_opened_ids_.clear();
    std::unordered_map<core::NoteId, core::NoteKind> kind_by_id;
    kind_by_id.reserve(all_notes.size());
    for (const core::NoteRecord& rec : all_notes) {
        kind_by_id.emplace(rec.id, rec.kind);
    }
    for (core::NoteId id : filtered_note_ids_) {
        const auto it = kind_by_id.find(id);
        if (it == kind_by_id.end()) {
            continue;
        }
        if (it->second == core::NoteKind::Temporary) {
            filtered_temp_ids_.push_back(id);
        } else {
            filtered_opened_ids_.push_back(id);
        }
    }
    if (hwnd_ != nullptr) {
        recompute_left_panel_layout(get_window_dpi_scale(hwnd_));
    }
}

void MainWindow::handle_store_event(const core::NoteEvent& ev) {
    if (ev.kind == core::NoteEventKind::NoteListReordered) {
        if (note_drag_.phase != NoteDragPhase::None) {
            cancel_note_drag();
        }
        if (rename_edit_ != nullptr || renaming_note_id_ != core::kInvalidNoteId) {
            commit_inline_rename(false);
        }
        info_tip_.hide();
        refresh_filtered_lists();
        if (hwnd_ != nullptr) {
            ::InvalidateRect(hwnd_, &left_list_px_, FALSE);
        }
        return;
    }
    if (note_drag_.phase != NoteDragPhase::None &&
        (ev.kind == core::NoteEventKind::NoteAdded ||
         ev.kind == core::NoteEventKind::NoteDeleted ||
         ev.kind == core::NoteEventKind::NoteClosed ||
         ev.kind == core::NoteEventKind::NoteMetadataChanged)) {
        cancel_note_drag();
    }
    if (ev.kind != core::NoteEventKind::NoteContentChanged || !search_query_utf8_.empty()) {
        info_tip_.hide();
    }
    note_pane_.on_note_store_event(coordinator_.store(), ev);
    if (ev.kind != core::NoteEventKind::NoteContentChanged || !search_query_utf8_.empty()) {
        refresh_filtered_lists();
    }

    const core::NoteId active = coordinator_.active_note_id();
    const bool rebound = (note_pane_.note_id() != active);
    if (rebound) {
        info_tip_.hide();
        note_pane_.bind_note(coordinator_.store(), active);
    }
    if (rebound || ev.kind != core::NoteEventKind::NoteContentChanged) {
        update_window_title();
    }

    if (hwnd_ != nullptr) {
        if (rebound || ev.kind != core::NoteEventKind::NoteContentChanged) {
            recompute_layout(true);
        } else if (note_pane_.is_edit_mode()) {
            note_pane_.refresh_editor_margins();
        }
        ::InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void MainWindow::select_note(core::NoteId id) {
    if (id != core::kInvalidNoteId && coordinator_.store().find(id) == nullptr) {
        return;
    }
    commit_inline_rename(false);
    info_tip_.hide();
    coordinator_.set_active_note_id(id);
    note_pane_.bind_note(coordinator_.store(), id);
    update_window_title();
    if (hwnd_ != nullptr) {
        recompute_layout(true);
        ::InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void MainWindow::update_window_title() noexcept {
    if (hwnd_ == nullptr || ::IsWindow(hwnd_) == FALSE) {
        return;
    }
    std::wstring next_caption =
        build_main_window_caption(coordinator_.store().find(coordinator_.active_note_id()));
    if (next_caption != cached_caption_) {
        cached_caption_ = std::move(next_caption);
        ::SetWindowTextW(hwnd_, cached_caption_.c_str());
    }
}

void MainWindow::schedule_temp_auto_save_timer() noexcept {
    if (hwnd_ != nullptr && ::IsWindow(hwnd_) != FALSE) {
        if (::SetTimer(hwnd_, kTempAutoSaveTimerId, kTempAutoSaveDebounceMs, nullptr) != 0) {
            temp_auto_save_timer_armed_ = true;
        }
    }
}

void MainWindow::cancel_temp_auto_save_timer() noexcept {
    if (hwnd_ != nullptr && ::IsWindow(hwnd_) != FALSE) {
        ::KillTimer(hwnd_, kTempAutoSaveTimerId);
    }
    temp_auto_save_timer_armed_ = false;
}

void MainWindow::restore_or_focus() {
    if (hwnd_ == nullptr || ::IsWindow(hwnd_) == FALSE) {
        return;
    }
    const bool is_desktop_pinned =
        (layer_manager_.requested_layer() == core::LayerMode::DesktopPinned);
    const bool hwnd_visible = (::IsWindowVisible(hwnd_) != FALSE);
    const bool is_hidden = !hwnd_visible || !layer_manager_.visible();

    if (is_hidden) {
        if (is_desktop_pinned) {
            const int show_cmd = (::IsZoomed(hwnd_) != FALSE) ? SW_SHOWNA : SW_SHOWNOACTIVATE;
            if (!layer_manager_.desktop_attached()) {
                layer_manager_.set_visible(hwnd_visible);
                (void)layer_manager_.apply_mode(core::LayerMode::DesktopPinned);
            }
            ::ShowWindow(hwnd_, show_cmd);
            layer_manager_.set_visible(::IsWindowVisible(hwnd_) != FALSE);
            ::SetWindowPos(hwnd_, HWND_BOTTOM, 0, 0, 0, 0,
                           SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        } else {
            layer_manager_.set_visible(true);
            ::ShowWindow(hwnd_, ::IsIconic(hwnd_) ? SW_RESTORE : SW_SHOW);
            ::SetForegroundWindow(hwnd_);
        }
        recompute_layout(true);
        ::InvalidateRect(hwnd_, nullptr, FALSE);
        return;
    }

    if (is_desktop_pinned) {
        if (::IsIconic(hwnd_) != FALSE) {
            if (!layer_manager_.desktop_attached()) {
                layer_manager_.set_visible(hwnd_visible);
                (void)layer_manager_.apply_mode(core::LayerMode::DesktopPinned);
            }
            ::ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
            layer_manager_.set_visible(::IsWindowVisible(hwnd_) != FALSE);
            ::SetWindowPos(hwnd_, HWND_BOTTOM, 0, 0, 0, 0,
                           SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
            recompute_layout(true);
            ::InvalidateRect(hwnd_, nullptr, FALSE);
        }
        return;
    }

    if (::IsIconic(hwnd_) != FALSE) {
        ::ShowWindow(hwnd_, SW_RESTORE);
    }
    ::SetForegroundWindow(hwnd_);
}

void MainWindow::apply_tray_layer_mode(core::LayerMode target) {
    if (hwnd_ == nullptr || ::IsWindow(hwnd_) == FALSE) {
        return;
    }
    switch (target) {
        case core::LayerMode::Normal:
        case core::LayerMode::AlwaysOnTop:
        case core::LayerMode::DesktopPinned:
            break;
        default:
            return;
    }

    cancel_note_drag();
    cancel_splitter_drag();
    info_tip_.hide();
    commit_inline_rename(true);

    const bool was_visible = (::IsWindowVisible(hwnd_) != FALSE);
    const bool is_desktop = (target == core::LayerMode::DesktopPinned);
    (void)layer_manager_.apply_mode(target);

    auto show_with_cmd = [&](int cmd_show, bool bring_foreground) {
        if (dialog_hooks_.on_show_window) {
            dialog_hooks_.on_show_window(hwnd_, cmd_show);
            layer_manager_.set_visible(true);
            return;
        }
        ::ShowWindow(hwnd_, cmd_show);
        layer_manager_.set_visible(::IsWindowVisible(hwnd_) != FALSE);
        if (is_desktop) {
            if (layer_manager_.desktop_attached()) {
                ::SetWindowPos(hwnd_, HWND_BOTTOM, 0, 0, 0, 0,
                               SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
            }
        } else if (bring_foreground) {
            ::SetForegroundWindow(hwnd_);
        }
    };

    if (!was_visible) {
        // Restore from Tray-Resident State (stay hidden in headless tests unless hooked/tray enabled).
        if (coordinator_.tray_enabled() || static_cast<bool>(dialog_hooks_.on_show_window)) {
            if (is_desktop) {
                const int show_cmd = (::IsZoomed(hwnd_) != FALSE) ? SW_SHOWNA : SW_SHOWNOACTIVATE;
                show_with_cmd(show_cmd, false);
            } else {
                const int show_cmd = (::IsIconic(hwnd_) != FALSE) ? SW_RESTORE : SW_SHOW;
                show_with_cmd(show_cmd, true);
            }
        }
    } else if (::IsIconic(hwnd_) != FALSE) {
        if (is_desktop) {
            show_with_cmd(SW_SHOWNOACTIVATE, false);
        } else {
            show_with_cmd(SW_RESTORE, true);
        }
    }

    recompute_layout(true);
    ::InvalidateRect(hwnd_, nullptr, FALSE);
    coordinator_.cache_main_window_state(capture_window_state());
    (void)coordinator_.save_session_manifest();
}

bool MainWindow::request_quit() {
    cancel_note_drag();
    cancel_splitter_drag();
    commit_inline_rename(true);

    if (coordinator_.store().has_dirty_opened_notes()) {
        const int choice = prompt_save_discard_cancel(
            L"Pin Notes — Unsaved Changes",
            L"One or more opened notes have unsaved changes.\n\n"
            L"Yes = Save All, No = Discard Changes, Cancel = Stay Open");
        if (choice == IDCANCEL) {
            return false;
        }
        if (choice == IDYES) {
            std::vector<core::NoteId> dirty_ids;
            for (const core::NoteRecord& rec : coordinator_.store().notes()) {
                if (rec.kind == core::NoteKind::Opened && rec.sync.dirty) {
                    dirty_ids.push_back(rec.id);
                }
            }
            for (core::NoteId id : dirty_ids) {
                if (!action_save_note(id)) {
                    return false;
                }
            }
        }
    }

    if (hwnd_ != nullptr && ::IsWindow(hwnd_) != FALSE) {
        coordinator_.cache_main_window_state(capture_window_state());
        quit_state_cached_ = true;
    }
    coordinator_.prepare_for_quit();
    (void)coordinator_.save_session_manifest();
    allow_quit_ = true;
    if (hwnd_ != nullptr && ::IsWindow(hwnd_) != FALSE) {
        ::DestroyWindow(hwnd_);
    }
    return true;
}

void MainWindow::refresh_watcher_banner() {
    const platform::FileWatcherStatus st = watcher_status_override_.has_value()
                                               ? *watcher_status_override_
                                               : coordinator_.file_watcher().status();
    if (st.skipped_over_cap_dirs > 0) {
        note_pane_.set_watcher_warning(std::wstring(kDefaultWatcherCapWarningText));
    } else if (st.failed_dirs > 0) {
        note_pane_.set_watcher_warning(std::wstring(kDefaultWatcherOfflineWarningText));
    } else {
        note_pane_.set_watcher_warning({});
    }
}

void MainWindow::set_watcher_status_override(
    std::optional<platform::FileWatcherStatus> status_override) {
    watcher_status_override_ = status_override;
    refresh_watcher_banner();
}

void MainWindow::set_dialog_hooks(MainWindowDialogHooks hooks) {
    dialog_hooks_ = std::move(hooks);
}

void MainWindow::refresh_viewer_typography() noexcept {
    info_tip_.hide();
    note_pane_.refresh_typography();
    if (hwnd_ != nullptr && ::IsWindow(hwnd_) != FALSE) {
        recompute_layout(true);
        ::InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

platform::UniqueHMenu MainWindow::build_view_menu() const {
    platform::UniqueHMenu menu(::CreatePopupMenu());
    platform::UniqueHMenu font_sub = platform::TrayController::build_font_size_submenu(
        kCmdViewFontSizeBase, coordinator_.viewer_font_size_dip());
    if (!menu || !font_sub) {
        return {};
    }
    if (::AppendMenuW(menu.get(), MF_POPUP, reinterpret_cast<UINT_PTR>(font_sub.get()),
                      L"Font Size") == FALSE) {
        return {};
    }
    (void)font_sub.release();
    return menu;
}

core::MainWindowState MainWindow::capture_window_state() const noexcept {
    core::MainWindowState st{};
    st.visible = (hwnd_ != nullptr && ::IsWindowVisible(hwnd_) != FALSE);
    st.layer = layer_manager_.requested_layer();
    st.bounds = (hwnd_ != nullptr) ? capture_normal_window_bounds(hwnd_) : core::WindowBounds{};
    st.chapters_collapsed = note_pane_.chapters_collapsed();
    st.left_panel_collapsed = left_panel_collapsed_;
    const int committed_left = (dragging_splitter_ == SplitterDragKind::Left)
                                   ? splitter_drag_start_width_dip_
                                   : left_panel_width_dip_;
    const int committed_chap = (dragging_splitter_ == SplitterDragKind::Chapters)
                                   ? splitter_drag_start_width_dip_
                                   : chapters_panel_width_dip_;
    st.left_panel_width_dip = core::clamp_left_panel_width_dip(committed_left);
    st.chapters_panel_width_dip = core::clamp_chapters_panel_width_dip(committed_chap);
    return st;
}

void MainWindow::set_left_panel_collapsed(bool collapsed) {
    if (left_panel_collapsed_ == collapsed) {
        return;
    }
    if (collapsed) {
        cancel_note_drag();
    }
    if (dragging_splitter_ == SplitterDragKind::Left) {
        cancel_splitter_drag();
    }
    commit_inline_rename(true);
    info_tip_.hide();
    left_panel_collapsed_ = collapsed;
    if (left_panel_collapsed_ && search_bar_.edit_hwnd() != nullptr &&
        ::GetFocus() == search_bar_.edit_hwnd()) {
        focus_active_note();
    }
    if (hwnd_ != nullptr) {
        recompute_layout(true);
        ::InvalidateRect(hwnd_, nullptr, FALSE);
    }
    coordinator_.cache_main_window_state(capture_window_state());
    (void)coordinator_.save_session_manifest();
}

void MainWindow::toggle_left_panel() {
    set_left_panel_collapsed(!left_panel_collapsed_);
}

void MainWindow::navigate_filtered_notes(int delta) {
    if (delta == 0) {
        return;
    }
    std::vector<core::NoteId> visual_order;
    visual_order.reserve(filtered_temp_ids_.size() + filtered_opened_ids_.size());
    visual_order.insert(visual_order.end(), filtered_temp_ids_.begin(), filtered_temp_ids_.end());
    visual_order.insert(visual_order.end(), filtered_opened_ids_.begin(),
                        filtered_opened_ids_.end());
    if (visual_order.empty()) {
        return;
    }
    const core::NoteId cur = coordinator_.active_note_id();
    const auto it = std::find(visual_order.begin(), visual_order.end(), cur);
    std::size_t target_idx = 0;
    if (it == visual_order.end()) {
        target_idx = (delta > 0) ? 0u : (visual_order.size() - 1u);
    } else {
        const std::ptrdiff_t cur_idx = std::distance(visual_order.begin(), it);
        const std::ptrdiff_t max_idx = static_cast<std::ptrdiff_t>(visual_order.size() - 1u);
        const std::ptrdiff_t next_idx = std::clamp<std::ptrdiff_t>(cur_idx + delta, 0, max_idx);
        target_idx = static_cast<std::size_t>(next_idx);
    }
    if (visual_order[target_idx] != cur) {
        select_note(visual_order[target_idx]);
    }
}

void MainWindow::focus_active_note() noexcept {
    if (note_pane_.is_edit_mode() && note_pane_.editor_host().is_created()) {
        note_pane_.editor_host().focus();
    } else if (hwnd_ != nullptr) {
        ::SetFocus(hwnd_);
    }
}

void MainWindow::paint_title_bar(HDC dc,
                                 const core::MainWindowLayout& layout,
                                 float scale,
                                 bool zoomed) const noexcept {
    const ThemePalette& pal = coordinator_.theme().palette;
    const RECT title_rc = to_win_rect(layout.title_bar, scale);
    fill_horizontal_gradient(dc, title_rc,
                             active_ ? pal.title_active_left : pal.title_inactive_left,
                             active_ ? pal.title_active_right : pal.title_inactive_right);

    const int title_h = static_cast<int>(title_rc.bottom - title_rc.top);
    const int icon_draw_px = (title_h > 2) ? std::min(title_h - 2, titlebar_icon_px_) : 0;
    const int icon_x = title_rc.left + dip_to_px(2.0f, scale);
    const int icon_y = title_rc.top + (title_h - icon_draw_px) / 2;
    HICON draw_icon = titlebar_icon_ ? titlebar_icon_.get() : fallback_small_icon_;
    if (draw_icon != nullptr && icon_draw_px > 0) {
        ::DrawIconEx(dc, icon_x, icon_y, draw_icon, icon_draw_px, icon_draw_px, 0, nullptr,
                     DI_NORMAL);
    }

    HGDIOBJ old_font = ::SelectObject(dc, font_ui_bold_.get());
    ::SetBkMode(dc, TRANSPARENT);
    ::SetTextColor(dc, active_ ? pal.title_text : pal.title_inactive_text);

    RECT text_rc = title_rc;
    text_rc.left = icon_x + ((draw_icon != nullptr && icon_draw_px > 0)
                                 ? (icon_draw_px + dip_to_px(4.0f, scale))
                                 : dip_to_px(4.0f, scale));
    text_rc.right = std::max<LONG>(
        text_rc.left,
        static_cast<LONG>(
            caption_buttons_[static_cast<std::size_t>(TitleButtonId::LayerNormal)].rect.x -
            dip_to_px(4.0f, scale)));
    if (text_rc.right > text_rc.left) {
        ::DrawTextW(dc, cached_caption_.c_str(), static_cast<int>(cached_caption_.size()),
                    &text_rc,
                    DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    }

    paint_win98_caption_buttons(dc, caption_buttons_, pressed_title_button_, zoomed, scale, pal,
                                brush_chrome_.get(), pen_hi_.get(), pen_face_.get(), pen_sh_.get(),
                                pen_dark_.get());
    ::SelectObject(dc, old_font);
}

void MainWindow::paint_left_panel(HDC dc,
                                  const core::MainWindowLayout& layout,
                                  float scale) const noexcept {
    if (!layout.show_left_panel || is_empty_rect(left_panel_px_)) {
        return;
    }

    const ThemePalette& pal = coordinator_.theme().palette;
    ::FillRect(dc, &left_panel_px_, brush_chrome_.get());

    // Header bar with compact File menu button.
    HGDIOBJ old_font = ::SelectObject(dc, font_ui_.get());
    ::SetBkMode(dc, TRANSPARENT);
    ::SetTextColor(dc, pal.text_primary);

    if (!is_empty_rect(btn_file_px_)) {
        ::FillRect(dc, &btn_file_px_, brush_chrome_.get());
        draw_bevel(dc, btn_file_px_, pressed_file_btn_, pen_hi_.get(), pen_face_.get(),
                   pen_sh_.get(), pen_dark_.get());
        RECT lrc = btn_file_px_;
        if (pressed_file_btn_) {
            ::OffsetRect(&lrc, 1, 1);
        }
        ::DrawTextW(dc, L"File", 4, &lrc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    }
    if (!is_empty_rect(btn_view_px_)) {
        ::FillRect(dc, &btn_view_px_, brush_chrome_.get());
        draw_bevel(dc, btn_view_px_, pressed_view_btn_, pen_hi_.get(), pen_face_.get(),
                   pen_sh_.get(), pen_dark_.get());
        RECT lrc = btn_view_px_;
        if (pressed_view_btn_) {
            ::OffsetRect(&lrc, 1, 1);
        }
        ::DrawTextW(dc, L"View", 4, &lrc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    }

    // Search bar sunken well with Search icon, placeholder, and inline 'x' clear button.
    search_bar_.paint_well(dc, brush_list_bg_.get(), brush_chrome_.get(), pen_hi_.get(),
                           pen_face_.get(), pen_sh_.get(), pen_dark_.get(), font_ui_.get());

    // Scrollable Temporary Notes + Opened Notes lists (precomputed geometry, visible-row culling).
    if (!is_empty_rect(left_list_px_)) {
        ::FillRect(dc, &left_list_px_, brush_list_bg_.get());
        const int saved_dc = ::SaveDC(dc);
        ::IntersectClipRect(dc, left_list_px_.left, left_list_px_.top, left_list_px_.right,
                            left_list_px_.bottom);

        const LeftListMetrics metrics = compute_left_list_metrics(scale);
        const int sec_h = metrics.sec_h;
        const int row_h = metrics.row_h;
        const int pad_x = dip_to_px(6.0f, scale);

        // Section 1: Temporary Notes header + "+ New" button (drawn only if visible).
        if (temp_hdr_px_.bottom > left_list_px_.top && temp_hdr_px_.top < left_list_px_.bottom) {
            ::FillRect(dc, &temp_hdr_px_, brush_chrome_.get());
            ::SelectObject(dc, font_ui_bold_.get());
            ::SetTextColor(dc, pal.text_primary);
            RECT th_text = temp_hdr_px_;
            th_text.left += pad_x;
            th_text.right = std::max<LONG>(th_text.left, btn_new_temp_draw_px_.left - 4);
            ::DrawTextW(dc, L"Temporary Notes", 15, &th_text,
                        DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
            ::SelectObject(dc, font_ui_.get());
            if (!is_empty_rect(btn_new_temp_draw_px_)) {
                ::FillRect(dc, &btn_new_temp_draw_px_, brush_chrome_.get());
                draw_bevel(dc, btn_new_temp_draw_px_, pressed_new_btn_, pen_hi_.get(),
                           pen_face_.get(), pen_sh_.get(), pen_dark_.get());
                RECT nl = btn_new_temp_draw_px_;
                if (pressed_new_btn_) {
                    ::OffsetRect(&nl, 1, 1);
                }
                ::DrawTextW(dc, L"+ New", 5, &nl,
                            DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            }
        }

        auto draw_note_rows = [&](const std::vector<core::NoteId>& ids, int start_y, bool is_temp) {
            if (ids.empty()) {
                RECT empty_rc{left_list_px_.left + pad_x, start_y,
                              left_list_px_.right - pad_x, start_y + row_h};
                if (empty_rc.bottom > left_list_px_.top && empty_rc.top < left_list_px_.bottom) {
                    ::SetTextColor(dc, pal.text_muted);
                    ::DrawTextW(dc, is_temp ? L"(No temporary notes)" : L"(No opened notes)", -1,
                                &empty_rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
                }
                return;
            }
            const int first_vis =
                std::max(0, (static_cast<int>(left_list_px_.top) - start_y) / row_h);
            const std::size_t count = ids.size();
            for (std::size_t i = static_cast<std::size_t>(first_vis); i < count; ++i) {
                const int ry = start_y + static_cast<int>(i) * row_h;
                if (ry >= left_list_px_.bottom) {
                    break;
                }
                if (ry + row_h <= left_list_px_.top) {
                    continue;
                }
                const core::NoteRecord* rec = coordinator_.store().find(ids[i]);
                if (rec == nullptr) {
                    continue;
                }
                const RECT rrc{left_list_px_.left, ry, left_list_px_.right, ry + row_h};
                const bool selected = (rec->id == coordinator_.active_note_id());
                const bool is_dragged_row =
                    (note_drag_.phase == NoteDragPhase::Active && rec->id == note_drag_.note_id);
                const COLORREF primary_ink = selected ? pal.selection_text : pal.text_primary;
                const COLORREF secondary_ink = selected ? pal.selection_text : pal.text_muted;
                if (selected) {
                    ::FillRect(dc, &rrc, brush_sel_bg_.get());
                } else if (is_dragged_row) {
                    ::FillRect(dc, &rrc, brush_chrome_.get());
                }
                if (is_dragged_row && rrc.right > rrc.left + 2 && rrc.bottom > rrc.top + 2) {
                    HGDIOBJ old_pen = ::SelectObject(dc, selected ? pen_hi_.get() : pen_sh_.get());
                    HGDIOBJ old_brush = ::SelectObject(dc, ::GetStockObject(NULL_BRUSH));
                    ::Rectangle(dc, rrc.left + 1, rrc.top, rrc.right - 1, rrc.bottom);
                    ::SelectObject(dc, old_brush);
                    ::SelectObject(dc, old_pen);
                }

                RECT trc = rrc;
                trc.left += pad_x;
                trc.right -= pad_x;

                if (rec->lock_mode != core::NoteLockMode::Unlocked) {
                    const int icon_sz = std::max(10, dip_to_px(10.0f, scale));
                    const int icon_y = rrc.top + (row_h - icon_sz) / 2;
                    const int icon_right = rrc.right - pad_x;
                    const int icon_left = icon_right - icon_sz;
                    if (icon_left > trc.left) {
                        const RECT icon_rc{icon_left, icon_y, icon_right, icon_y + icon_sz};
                        const bool is_read_only = (rec->lock_mode == core::NoteLockMode::ReadOnly);
                        const ClassicIcon lock_icon =
                            is_read_only ? ClassicIcon::LockClosed : ClassicIcon::LockOpen;
                        const COLORREF lock_ink =
                            selected ? pal.selection_text
                                     : (is_read_only ? pal.lock_read_only_ink
                                                     : pal.lock_view_only_ink);
                        draw_pixel_icon(dc, icon_rc, lock_icon, lock_ink, scale);
                        trc.right = std::max<LONG>(trc.left, icon_left - dip_to_px(4.0f, scale));
                    }
                }

                draw_note_display_title(dc, trc, rec, font_ui_.get(), font_ui_.get(), primary_ink,
                                        secondary_ink, L"Untitled");
            }
        };

        draw_note_rows(filtered_temp_ids_, temp_hdr_px_.top + sec_h, true);

        // Section 2: Opened Notes header (drawn only if visible).
        if (open_hdr_px_.bottom > left_list_px_.top && open_hdr_px_.top < left_list_px_.bottom) {
            ::FillRect(dc, &open_hdr_px_, brush_chrome_.get());
            ::SelectObject(dc, font_ui_bold_.get());
            ::SetTextColor(dc, pal.text_primary);
            RECT oh_text = open_hdr_px_;
            oh_text.left += pad_x;
            ::DrawTextW(dc, L"Opened Notes", 12, &oh_text,
                        DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
            ::SelectObject(dc, font_ui_.get());
        }

        draw_note_rows(filtered_opened_ids_, open_hdr_px_.top + sec_h, false);

        if (note_drag_.phase == NoteDragPhase::Active && !note_drag_.target.is_no_op &&
            left_list_px_.right - left_list_px_.left >= 8 &&
            left_list_px_.bottom - left_list_px_.top >= 4) {
            const int cy = std::clamp<int>(note_drag_.target.indicator_y_px,
                                           static_cast<int>(left_list_px_.top) + 2,
                                           static_cast<int>(left_list_px_.bottom) - 2);
            const int x0 = static_cast<int>(left_list_px_.left) + 2;
            const int x1 = static_cast<int>(left_list_px_.right) - 2;
            const RECT bar_rc{x0, cy - 1, x1, cy + 1};
            const RECT tick_l{x0, cy - 2, x0 + 2, cy + 2};
            const RECT tick_r{x1 - 2, cy - 2, x1, cy + 2};
            ::FillRect(dc, &bar_rc, brush_sel_bg_.get());
            ::FillRect(dc, &tick_l, brush_sel_bg_.get());
            ::FillRect(dc, &tick_r, brush_sel_bg_.get());
        }

        ::RestoreDC(dc, saved_dc);
    }

    draw_bevel(dc, left_panel_px_, true, pen_hi_.get(), pen_face_.get(), pen_sh_.get(),
               pen_dark_.get());
    ::SelectObject(dc, old_font);
}

void MainWindow::paint_to_dc(HDC target_dc) {
    RECT cr{};
    if (hwnd_ == nullptr || target_dc == nullptr || ::GetClientRect(hwnd_, &cr) == FALSE) {
        return;
    }
    const int width = static_cast<int>(cr.right - cr.left);
    const int height = static_cast<int>(cr.bottom - cr.top);
    if (width <= 0 || height <= 0) {
        return;
    }

    const bool use_back = ensure_back_buffer(target_dc, width, height);
    HDC dc = use_back ? back_dc_.get() : target_dc;

    const float scale = get_window_dpi_scale(hwnd_);
    const bool zoomed = (::IsZoomed(hwnd_) != FALSE);
    const core::SizeDip client_dip{
        static_cast<float>(width) / scale,
        static_cast<float>(height) / scale,
    };
    const core::NoteFormat fmt = note_pane_.effective_format(coordinator_.store());
    const core::ChaptersVisibility chap_vis = note_pane_.chapters_collapsed()
                                                  ? core::ChaptersVisibility::Collapsed
                                                  : core::ChaptersVisibility::Expanded;
    const core::MainWindowLayout layout = compute_win98_main_layout(
        client_dip, fmt, chap_vis, zoomed, left_panel_collapsed_,
        static_cast<float>(left_panel_width_dip_), static_cast<float>(chapters_panel_width_dip_));

    // 1. Base Win98 #D4D0C8 chrome fill.
    ::FillRect(dc, &cr, brush_chrome_.get());

    // 2. Title bar + icon + Layer Mode & system buttons.
    paint_title_bar(dc, layout, scale, zoomed);

    // 3. Left Panel (File button, Search well, Temp & Opened lists).
    paint_left_panel(dc, layout, scale);

    // 4. Embedded NotePaneView (Middle Panel + .md-only Chapters Panel).
    ensure_dc_render_target();
    HRESULT d2d_hr = note_pane_.paint(dc, dc_rt_.get(), coordinator_.store());
    if (d2d_hr == static_cast<HRESULT>(D2DERR_RECREATE_TARGET)) {
        dc_rt_.reset();
        ensure_dc_render_target();
        (void)note_pane_.paint(dc, dc_rt_.get(), coordinator_.store());
    }

    // 4b. Classic Win98 etched splitter grips on visible splitters.
    if (layout.show_left_panel && !layout.left_splitter.empty()) {
        draw_win98_splitter_grip(dc, to_win_rect(layout.left_splitter, scale), pen_hi_.get(),
                                 pen_sh_.get());
    }
    if (layout.show_chapters_panel && !layout.chapters_splitter.empty()) {
        draw_win98_splitter_grip(dc, to_win_rect(layout.chapters_splitter, scale), pen_hi_.get(),
                                 pen_sh_.get());
    }

    // 5. Outer 2px raised 3D eXperience11 Classic window frame when not maximized.
    if (!zoomed) {
        draw_classic_window_frame(dc, cr, pen_face_.get(), pen_hi_.get(), pen_sh_.get(),
                                  pen_frame_dark_.get());
    }

    if (use_back) {
        ::BitBlt(target_dc, 0, 0, width, height, dc, 0, 0, SRCCOPY);
    }
}

int MainWindow::hit_title_button(int x_px, int y_px) const noexcept {
    for (std::size_t i = 0; i < caption_buttons_.size(); ++i) {
        if (contains_px(caption_buttons_[i].rect, x_px, y_px)) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

void MainWindow::trigger_title_button(TitleButtonId id) {
    switch (id) {
        case TitleButtonId::LayerNormal:
            (void)layer_manager_.apply_mode(core::LayerMode::Normal);
            break;
        case TitleButtonId::LayerTop:
            (void)layer_manager_.apply_mode(core::LayerMode::AlwaysOnTop);
            break;
        case TitleButtonId::LayerDesktop:
            (void)layer_manager_.apply_mode(core::LayerMode::DesktopPinned);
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
    recompute_layout(true);
    ::InvalidateRect(hwnd_, nullptr, FALSE);
}

const MainWindow::ListRowHit* MainWindow::hit_list_row(int x_px, int y_px) const noexcept {
    if (!pt_in_rect(left_list_px_, x_px, y_px)) {
        return nullptr;
    }
    for (const ListRowHit& row : list_row_hits_) {
        if (pt_in_rect(row.rect_px, x_px, y_px)) {
            return &row;
        }
    }
    return nullptr;
}

std::optional<RECT> MainWindow::note_row_rect_px(core::NoteId id) const noexcept {
    for (const ListRowHit& row : list_row_hits_) {
        if (row.note_id == id) {
            return row.rect_px;
        }
    }
    return std::nullopt;
}

bool MainWindow::wants_splitter_cursor(int x_px, int y_px) const noexcept {
    return (show_left_panel_ && pt_in_rect(left_splitter_hit_px_, x_px, y_px)) ||
           (show_chapters_panel_ && pt_in_rect(chapters_splitter_hit_px_, x_px, y_px));
}

void MainWindow::update_splitter_drag(int x_px) {
    if (dragging_splitter_ == SplitterDragKind::None || hwnd_ == nullptr) {
        return;
    }
    RECT cr{};
    if (::GetClientRect(hwnd_, &cr) == FALSE) {
        return;
    }
    const int width_px = static_cast<int>(cr.right - cr.left);
    if (width_px <= 0) {
        return;
    }

    const float scale = get_window_dpi_scale(hwnd_);
    const bool zoomed = (::IsZoomed(hwnd_) != FALSE);
    const float split_w = default_win98_theme().splitter_thickness_dip;

    if (dragging_splitter_ == SplitterDragKind::Left) {
        const float other_w =
            (splitter_drag_chapters_was_shown_ && show_chapters_panel_)
                ? (static_cast<float>(chapters_panel_width_dip_) + split_w)
                : 0.0f;
        const int clamped = compute_splitter_drag_width_dip(
            width_px, scale, zoomed, splitter_drag_start_x_px_, x_px,
            splitter_drag_start_width_dip_, +1.0f, other_w, core::kMinLeftPanelWidthDip,
            core::kMaxLeftPanelWidthDip);
        if (clamped != left_panel_width_dip_) {
            left_panel_width_dip_ = clamped;
            recompute_layout(true, /*rebuild_view_layout=*/false);
            ::InvalidateRect(hwnd_, nullptr, FALSE);
        }
    } else if (dragging_splitter_ == SplitterDragKind::Chapters) {
        const float other_w =
            show_left_panel_ ? (static_cast<float>(left_panel_width_dip_) + split_w) : 0.0f;
        const int clamped = compute_splitter_drag_width_dip(
            width_px, scale, zoomed, splitter_drag_start_x_px_, x_px,
            splitter_drag_start_width_dip_, -1.0f, other_w, core::kMinChaptersPanelWidthDip,
            core::kMaxChaptersPanelWidthDip);
        if (clamped != chapters_panel_width_dip_) {
            chapters_panel_width_dip_ = clamped;
            recompute_layout(true, /*rebuild_view_layout=*/false);
            ::InvalidateRect(hwnd_, nullptr, FALSE);
        }
    }
}

bool MainWindow::abort_splitter_drag_state() noexcept {
    if (dragging_splitter_ == SplitterDragKind::None) {
        return false;
    }
    const SplitterDragKind kind = dragging_splitter_;
    const int restore_width = splitter_drag_start_width_dip_;
    dragging_splitter_ = SplitterDragKind::None;
    splitter_drag_chapters_was_shown_ = false;
    if (kind == SplitterDragKind::Left) {
        left_panel_width_dip_ = core::clamp_left_panel_width_dip(restore_width);
    } else if (kind == SplitterDragKind::Chapters) {
        chapters_panel_width_dip_ = core::clamp_chapters_panel_width_dip(restore_width);
    }
    if (hwnd_ != nullptr && ::GetCapture() == hwnd_) {
        ::ReleaseCapture();
    }
    return true;
}

void MainWindow::cancel_splitter_drag() {
    if (!abort_splitter_drag_state()) {
        return;
    }
    if (hwnd_ != nullptr) {
        recompute_layout(true);
        ::InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void MainWindow::update_note_drag_target(int pointer_y_px) {
    if (note_drag_.phase == NoteDragPhase::None || hwnd_ == nullptr) {
        return;
    }
    const LeftListMetrics metrics = compute_left_list_metrics(get_window_dpi_scale(hwnd_));
    const bool is_temp = (note_drag_.note_kind == core::NoteKind::Temporary);
    const std::size_t row_count =
        is_temp ? filtered_temp_ids_.size() : filtered_opened_ids_.size();
    const int start_y = is_temp ? (static_cast<int>(temp_hdr_px_.top) + metrics.sec_h)
                                : (static_cast<int>(open_hdr_px_.top) + metrics.sec_h);
    note_drag_.target = compute_uniform_note_reorder_target(
        pointer_y_px, start_y, row_count, metrics.row_h, note_drag_.source_index);
}

void MainWindow::cancel_note_drag() noexcept {
    if (note_drag_.phase == NoteDragPhase::None) {
        return;
    }
    const bool was_active = (note_drag_.phase == NoteDragPhase::Active);
    note_drag_ = NoteDragState{};
    if (was_active && hwnd_ != nullptr && ::GetCapture() == hwnd_) {
        ::ReleaseCapture();
    }
    if (was_active && hwnd_ != nullptr && !is_empty_rect(left_list_px_)) {
        ::InvalidateRect(hwnd_, &left_list_px_, FALSE);
    }
}

void MainWindow::update_hover_tooltip(int x_px, int y_px) {
    if (hwnd_ == nullptr) {
        return;
    }
    if (wants_splitter_cursor(x_px, y_px)) {
        info_tip_.hide();
        return;
    }
    const float scale = get_window_dpi_scale(hwnd_);

    const int btn_idx = hit_title_button(x_px, y_px);
    if (btn_idx >= 0) {
        const RECT anchor = to_win_rect(caption_buttons_[static_cast<std::size_t>(btn_idx)].rect);
        const bool zoomed = (::IsZoomed(hwnd_) != FALSE);
        const std::wstring_view tip_text = win98_caption_button_tooltip(
            static_cast<std::size_t>(btn_idx), zoomed, L"Close to Tray");
        info_tip_.update_hover(hwnd_, btn_idx, anchor, tip_text, scale);
        return;
    }

    if (search_bar_.hit_clear_button(x_px, y_px)) {
        info_tip_.update_hover(hwnd_, 10, search_bar_.clear_button_rect_px(),
                               L"Clear Search (Esc)", scale);
        return;
    }

    if (const auto pane_tip = note_pane_.hit_test_tooltip(coordinator_.store(), x_px, y_px);
        pane_tip.has_value()) {
        info_tip_.update_hover(hwnd_, pane_tip->zone_id, pane_tip->anchor_client_rc,
                               pane_tip->text, scale);
        return;
    }

    if (const ListRowHit* row = hit_list_row(x_px, y_px); row != nullptr && !row->is_temp) {
        if (const core::NoteRecord* rec = coordinator_.store().find(row->note_id);
            rec != nullptr && !rec->display_path.empty()) {
            if (auto wide_path = platform::utf8_to_wide(rec->display_path);
                wide_path.has_value() && !wide_path->empty()) {
                const int zone = 1000 + static_cast<int>(rec->id & 0x7FFF);
                info_tip_.update_hover(hwnd_, zone, row->rect_px, *wide_path, scale);
                return;
            }
        }
    }

    info_tip_.hide();
}

bool MainWindow::confirm_yes_no(std::wstring_view title, std::wstring_view msg) const {
    return confirm_yes_no_dialog(hwnd_, title, msg, &dialog_hooks_.prompt_confirm_yes_no);
}

int MainWindow::prompt_save_discard_cancel(std::wstring_view title, std::wstring_view msg) const {
    if (dialog_hooks_.prompt_save_discard_cancel) {
        return dialog_hooks_.prompt_save_discard_cancel(hwnd_, title, msg);
    }
    std::wstring t(title);
    std::wstring m(msg);
    return ::MessageBoxW(hwnd_, m.c_str(), t.c_str(), MB_YESNOCANCEL | MB_ICONWARNING);
}

std::optional<std::wstring> MainWindow::pick_open_file_path() const {
    if (dialog_hooks_.pick_open_file) {
        return dialog_hooks_.pick_open_file(hwnd_);
    }
    std::wstring buf(32768, L'\0');
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd_;
    ofn.lpstrFilter =
        L"Markdown & Text (*.md;*.txt)\0*.md;*.txt\0Markdown (*.md)\0*.md\0Text (*.txt)\0*.txt\0All Files (*.*)\0*.*\0";
    ofn.lpstrFile = buf.data();
    ofn.nMaxFile = static_cast<DWORD>(buf.size());
    ofn.Flags = OFN_NOCHANGEDIR | OFN_EXPLORER | OFN_FILEMUSTEXIST;
    if (::GetOpenFileNameW(&ofn) == FALSE) {
        return std::nullopt;
    }
    buf.resize(std::wcslen(buf.c_str()));
    return buf;
}

std::optional<std::wstring> MainWindow::pick_save_file_path(
    std::wstring_view suggested_name) const {
    return pick_save_file_dialog(hwnd_, suggested_name, &dialog_hooks_.pick_save_file);
}

void MainWindow::action_new_temporary_note() {
    const core::NoteId id = coordinator_.create_temporary_note();
    if (id != core::kInvalidNoteId) {
        select_note(id);
        if (hwnd_ != nullptr && ::IsWindowVisible(hwnd_) != FALSE && active_ &&
            note_pane_.is_edit_mode()) {
            note_pane_.editor_host().focus();
        }
    }
}

void MainWindow::action_open_file() {
    const auto path = pick_open_file_path();
    if (!path.has_value() || path->empty()) {
        return;
    }
    const OpenFileOutcome res = coordinator_.open_file_from_wide_path(*path);
    if (res.status == OpenFileStatus::Ok || res.status == OpenFileStatus::AlreadyOpen) {
        select_note(res.note_id);
    } else if (res.status == OpenFileStatus::InvalidUtf8) {
        coordinator_.notify_user_message(
            hwnd_, L"Pin Notes — Open File",
            L"The selected file is not valid UTF-8 and could not be opened.",
            MB_OK | MB_ICONWARNING);
    } else {
        coordinator_.notify_user_message(
            hwnd_, L"Pin Notes — Open File",
            L"Could not open the selected file.", MB_OK | MB_ICONWARNING);
    }
}

bool MainWindow::action_save_note(core::NoteId id) {
    const SaveDialogCallbacks callbacks{&dialog_hooks_.prompt_confirm_yes_no,
                                        &dialog_hooks_.pick_save_file};
    return execute_save_note_action(hwnd_, coordinator_, id, callbacks);
}

bool MainWindow::action_save_note_as(core::NoteId id) {
    const SaveDialogCallbacks callbacks{&dialog_hooks_.prompt_confirm_yes_no,
                                        &dialog_hooks_.pick_save_file};
    return execute_save_note_as_action(hwnd_, coordinator_, id, callbacks);
}

bool MainWindow::action_close_opened_note(core::NoteId id) {
    const core::NoteRecord* rec = coordinator_.store().find(id);
    if (rec == nullptr || rec->kind != core::NoteKind::Opened) {
        return false;
    }
    if (rec->sync.dirty) {
        const int choice = prompt_save_discard_cancel(
            L"Pin Notes — Unsaved Changes",
            L"This note has unsaved changes.\n\nYes = Save, No = Discard, Cancel = Keep Open");
        if (choice == IDCANCEL) {
            return false;
        }
        if (choice == IDYES && !action_save_note(id)) {
            return false;
        }
    }
    return coordinator_.close_opened_note(id);
}

void MainWindow::action_delete_temporary_note(core::NoteId id) {
    const core::NoteRecord* rec = coordinator_.store().find(id);
    if (rec == nullptr || rec->kind != core::NoteKind::Temporary) {
        return;
    }
    if (!confirm_yes_no(L"Pin Notes — Delete Temporary Note",
                        L"Permanently delete this Temporary Note?")) {
        return;
    }
    (void)coordinator_.delete_temporary_note(id);
}

void MainWindow::show_file_menu() {
    platform::UniqueHMenu menu(::CreatePopupMenu());
    if (!menu) {
        return;
    }
    const core::NoteId active_id = coordinator_.active_note_id();
    const core::NoteRecord* active_rec = coordinator_.store().find(active_id);
    const bool has_active = (active_rec != nullptr);
    const bool can_save_active =
        has_active && (active_rec->lock_mode != core::NoteLockMode::ReadOnly);
    const bool startup_on = coordinator_.is_run_on_startup_enabled();

    ::AppendMenuW(menu.get(), MF_STRING, kCmdFileNewTemp, L"New Temporary Note\tCtrl+N");
    ::AppendMenuW(menu.get(), MF_STRING, kCmdFileOpen, L"Open...\tCtrl+O");
    ::AppendMenuW(menu.get(), MF_STRING | (can_save_active ? 0u : MF_GRAYED), kCmdFileSave,
                  L"Save\tCtrl+S");
    ::AppendMenuW(menu.get(), MF_STRING | (has_active ? 0u : MF_GRAYED), kCmdFileSaveAs,
                  L"Save As...\tCtrl+Shift+S");
    ::AppendMenuW(menu.get(), MF_SEPARATOR, 0, nullptr);
    ::AppendMenuW(menu.get(), MF_STRING | (startup_on ? MF_CHECKED : MF_UNCHECKED),
                  kCmdFileRunOnStartup, L"Run on Startup");
    ::AppendMenuW(menu.get(), MF_SEPARATOR, 0, nullptr);
    ::AppendMenuW(menu.get(), MF_STRING, kCmdFileQuit, L"Quit");

    POINT pt{btn_file_px_.left, btn_file_px_.bottom};
    ::ClientToScreen(hwnd_, &pt);
    const UINT cmd = static_cast<UINT>(::TrackPopupMenuEx(
        menu.get(), TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RETURNCMD | TPM_NONOTIFY,
        pt.x, pt.y, hwnd_, nullptr));

    switch (cmd) {
        case kCmdFileNewTemp:
            action_new_temporary_note();
            break;
        case kCmdFileOpen:
            action_open_file();
            break;
        case kCmdFileSave:
            (void)action_save_note(active_id);
            break;
        case kCmdFileSaveAs:
            (void)action_save_note_as(active_id);
            break;
        case kCmdFileRunOnStartup:
            (void)coordinator_.toggle_run_on_startup(hwnd_);
            break;
        case kCmdFileQuit:
            (void)request_quit();
            break;
        default:
            break;
    }
}

void MainWindow::show_view_menu() {
    platform::UniqueHMenu menu = build_view_menu();
    if (!menu) {
        return;
    }
    POINT pt{btn_view_px_.left, btn_view_px_.bottom};
    ::ClientToScreen(hwnd_, &pt);
    const UINT cmd = static_cast<UINT>(::TrackPopupMenuEx(
        menu.get(), TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RETURNCMD | TPM_NONOTIFY,
        pt.x, pt.y, hwnd_, nullptr));
    if (const auto chosen_dip =
            platform::TrayController::font_size_from_command_id(cmd, kCmdViewFontSizeBase);
        chosen_dip.has_value()) {
        (void)coordinator_.set_viewer_font_size_dip(*chosen_dip);
    }
}

bool MainWindow::action_set_note_lock_mode(core::NoteId id, core::NoteLockMode target_mode) {
    if (!core::is_valid_lock_mode(target_mode)) {
        return false;
    }
    commit_inline_rename(true);
    const core::NoteRecord* rec = coordinator_.store().find(id);
    if (rec == nullptr) {
        return false;
    }
    if (rec->lock_mode == target_mode) {
        return true;
    }
    if (rec->kind == core::NoteKind::Opened && rec->sync.dirty &&
        target_mode != core::NoteLockMode::Unlocked) {
        const int choice = prompt_save_discard_cancel(
            L"Pin Notes \u2014 Unsaved Changes",
            L"This note has unsaved changes that must be saved or discarded before locking.\n\n"
            L"Yes = Save, No = Discard Changes, Cancel = Abort Lock");
        if (choice == IDCANCEL) {
            return false;
        }
        if (choice == IDYES) {
            if (!action_save_note(id)) {
                return false;
            }
        } else if (choice == IDNO) {
            if (!coordinator_.reload_note_from_disk(id)) {
                return false;
            }
        } else {
            return false;
        }
        if (coordinator_.store().find(id) == nullptr) {
            return false;
        }
    }
    return coordinator_.set_note_lock_mode(id, target_mode);
}

void MainWindow::action_set_display_name(core::NoteId id) {
    cancel_note_drag();
    const core::NoteRecord* rec = coordinator_.store().find(id);
    if (rec == nullptr || rec->kind != core::NoteKind::Opened) {
        return;
    }
    std::wstring current_w;
    if (auto conv = platform::utf8_to_wide(rec->display_alias); conv.has_value()) {
        current_w = std::move(*conv);
    }

    if (dialog_hooks_.prompt_rename) {
        if (auto next = dialog_hooks_.prompt_rename(hwnd_, current_w); next.has_value()) {
            if (auto u8 = platform::wide_to_utf8(*next); u8.has_value()) {
                (void)coordinator_.set_note_display_alias(id, *u8);
            }
        }
        return;
    }

    launch_inline_edit(id, current_w, true);
}

void MainWindow::show_note_context_menu(core::NoteId note_id,
                                        bool is_temp,
                                        int screen_x,
                                        int screen_y) {
    const core::NoteRecord* rec = coordinator_.store().find(note_id);
    if (rec == nullptr) {
        return;
    }
    const core::NoteLockMode lock_mode = rec->lock_mode;

    platform::UniqueHMenu menu(::CreatePopupMenu());
    if (!menu) {
        return;
    }
    ::AppendMenuW(menu.get(), MF_STRING, kCmdCtxOpenWindow, L"Open as Window");
    if (is_temp) {
        ::AppendMenuW(menu.get(), MF_STRING, kCmdCtxRename, L"Rename...");
        ::AppendMenuW(menu.get(), MF_STRING, kCmdCtxSaveAs, L"Save As...");
        ::AppendMenuW(menu.get(), MF_SEPARATOR, 0, nullptr);
        ::AppendMenuW(
            menu.get(),
            MF_STRING | (lock_mode == core::NoteLockMode::ViewOnly ? MF_CHECKED : MF_UNCHECKED),
            kCmdCtxLockViewOnly, L"Lock to View Mode");
        ::AppendMenuW(
            menu.get(),
            MF_STRING | (lock_mode == core::NoteLockMode::ReadOnly ? MF_CHECKED : MF_UNCHECKED),
            kCmdCtxLockReadOnly, L"Lock to Read-Only");
        ::AppendMenuW(menu.get(), MF_SEPARATOR, 0, nullptr);
        ::AppendMenuW(menu.get(), MF_STRING, kCmdCtxDelete, L"Delete...");
    } else {
        ::AppendMenuW(menu.get(), MF_STRING, kCmdCtxSetDisplayName, L"Set Display Name...");
        ::AppendMenuW(menu.get(),
                      MF_STRING | (lock_mode == core::NoteLockMode::ReadOnly ? MF_GRAYED : 0u),
                      kCmdCtxSave, L"Save");
        ::AppendMenuW(menu.get(), MF_STRING, kCmdCtxSaveAs, L"Save As...");
        ::AppendMenuW(menu.get(), MF_SEPARATOR, 0, nullptr);
        ::AppendMenuW(
            menu.get(),
            MF_STRING | (lock_mode == core::NoteLockMode::ViewOnly ? MF_CHECKED : MF_UNCHECKED),
            kCmdCtxLockViewOnly, L"Lock to View Mode");
        ::AppendMenuW(
            menu.get(),
            MF_STRING | (lock_mode == core::NoteLockMode::ReadOnly ? MF_CHECKED : MF_UNCHECKED),
            kCmdCtxLockReadOnly, L"Lock to Read-Only");
        ::AppendMenuW(menu.get(), MF_SEPARATOR, 0, nullptr);
        ::AppendMenuW(menu.get(), MF_STRING, kCmdCtxClose, L"Close Note");
    }

    const UINT cmd = static_cast<UINT>(::TrackPopupMenuEx(
        menu.get(), TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RETURNCMD | TPM_NONOTIFY,
        screen_x, screen_y, hwnd_, nullptr));

    switch (cmd) {
        case kCmdCtxOpenWindow:
            (void)coordinator_.open_or_focus_popout(note_id, nullptr, true);
            break;
        case kCmdCtxRename:
            begin_inline_rename(note_id);
            break;
        case kCmdCtxSetDisplayName:
            action_set_display_name(note_id);
            break;
        case kCmdCtxSave:
            (void)action_save_note(note_id);
            break;
        case kCmdCtxSaveAs:
            (void)action_save_note_as(note_id);
            break;
        case kCmdCtxLockViewOnly: {
            const core::NoteRecord* cur = coordinator_.store().find(note_id);
            if (cur != nullptr) {
                const core::NoteLockMode target =
                    (cur->lock_mode == core::NoteLockMode::ViewOnly)
                        ? core::NoteLockMode::Unlocked
                        : core::NoteLockMode::ViewOnly;
                (void)action_set_note_lock_mode(note_id, target);
            }
            break;
        }
        case kCmdCtxLockReadOnly: {
            const core::NoteRecord* cur = coordinator_.store().find(note_id);
            if (cur != nullptr) {
                const core::NoteLockMode target =
                    (cur->lock_mode == core::NoteLockMode::ReadOnly)
                        ? core::NoteLockMode::Unlocked
                        : core::NoteLockMode::ReadOnly;
                (void)action_set_note_lock_mode(note_id, target);
            }
            break;
        }
        case kCmdCtxDelete:
            action_delete_temporary_note(note_id);
            break;
        case kCmdCtxClose:
            (void)action_close_opened_note(note_id);
            break;
        default:
            break;
    }
}

LRESULT CALLBACK MainWindow::rename_edit_subclass_proc(HWND hwnd,
                                                       UINT msg,
                                                       WPARAM wparam,
                                                       LPARAM lparam) {
    auto* self = reinterpret_cast<MainWindow*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (self != nullptr) {
        if (msg == WM_KEYDOWN) {
            if (wparam == VK_RETURN) {
                self->commit_inline_rename(true);
                return 0;
            }
            if (wparam == VK_ESCAPE) {
                self->commit_inline_rename(false);
                return 0;
            }
        }
        if (msg == WM_MOUSEWHEEL) {
            HWND parent = self->hwnd_;
            if (parent != nullptr && ::IsWindow(parent) != FALSE) {
                return ::SendMessageW(parent, msg, wparam, lparam);
            }
            return 0;
        }
        if (self->rename_orig_proc_ != nullptr) {
            return ::CallWindowProcW(self->rename_orig_proc_, hwnd, msg, wparam, lparam);
        }
    }
    return ::DefWindowProcW(hwnd, msg, wparam, lparam);
}

void MainWindow::begin_inline_rename(core::NoteId note_id) {
    cancel_note_drag();
    const core::NoteRecord* rec = coordinator_.store().find(note_id);
    if (rec == nullptr || rec->kind != core::NoteKind::Temporary) {
        return;
    }
    std::wstring current_w;
    if (auto conv = platform::utf8_to_wide(rec->title); conv.has_value()) {
        current_w = std::move(*conv);
    }

    if (dialog_hooks_.prompt_rename) {
        if (auto next = dialog_hooks_.prompt_rename(hwnd_, current_w);
            next.has_value() && !next->empty()) {
            if (auto u8 = platform::wide_to_utf8(*next); u8.has_value()) {
                (void)coordinator_.rename_temporary_note(note_id, *u8);
            }
        }
        return;
    }

    launch_inline_edit(note_id, current_w, false);
}

void MainWindow::launch_inline_edit(core::NoteId note_id,
                                    std::wstring_view initial_text,
                                    bool is_display_alias) {
    cancel_note_drag();
    commit_inline_rename(false);
    if (!show_left_panel_ || is_empty_rect(left_list_px_)) {
        return;
    }
    RECT row_rc = left_list_px_;
    row_rc.bottom = std::min(row_rc.bottom, row_rc.top + 24);
    for (const ListRowHit& hit : list_row_hits_) {
        if (hit.note_id == note_id) {
            row_rc = hit.rect_px;
            break;
        }
    }

    std::wstring initial_w(initial_text);
    rename_edit_ = ::CreateWindowExW(
        0, L"EDIT", initial_w.c_str(),
        WS_CHILD | WS_VISIBLE | WS_BORDER | ES_LEFT | ES_AUTOHSCROLL,
        row_rc.left + 2, row_rc.top,
        std::max<int>(40, static_cast<int>(row_rc.right - row_rc.left) - 4),
        std::max<int>(18, static_cast<int>(row_rc.bottom - row_rc.top)),
        hwnd_, reinterpret_cast<HMENU>(static_cast<std::uintptr_t>(kRenameEditControlId)),
        instance_, nullptr);
    if (rename_edit_ == nullptr) {
        return;
    }
    renaming_note_id_ = note_id;
    renaming_display_alias_ = is_display_alias;
    if (font_ui_) {
        ::SendMessageW(rename_edit_, WM_SETFONT, reinterpret_cast<WPARAM>(font_ui_.get()), TRUE);
    }
    ::SetWindowLongPtrW(rename_edit_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
    rename_orig_proc_ = reinterpret_cast<WNDPROC>(::SetWindowLongPtrW(
        rename_edit_, GWLP_WNDPROC,
        reinterpret_cast<LONG_PTR>(&MainWindow::rename_edit_subclass_proc)));
    ::SetFocus(rename_edit_);
    ::SendMessageW(rename_edit_, EM_SETSEL, 0, -1);
}

void MainWindow::commit_inline_rename(bool apply) {
    if (rename_edit_ == nullptr) {
        renaming_note_id_ = core::kInvalidNoteId;
        renaming_display_alias_ = false;
        return;
    }
    HWND edit = rename_edit_;
    const core::NoteId target_id = renaming_note_id_;
    const bool is_alias = renaming_display_alias_;
    rename_edit_ = nullptr;
    renaming_note_id_ = core::kInvalidNoteId;
    renaming_display_alias_ = false;

    std::wstring text;
    if (apply && target_id != core::kInvalidNoteId) {
        const int len = ::GetWindowTextLengthW(edit);
        if (len > 0) {
            text.resize(static_cast<std::size_t>(len) + 1u);
            const int got = ::GetWindowTextW(edit, text.data(), len + 1);
            text.resize(static_cast<std::size_t>(std::max(0, got)));
        }
    }

    if (rename_orig_proc_ != nullptr) {
        ::SetWindowLongPtrW(edit, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(rename_orig_proc_));
        rename_orig_proc_ = nullptr;
    }
    ::SetWindowLongPtrW(edit, GWLP_USERDATA, 0);
    ::DestroyWindow(edit);

    if (apply && target_id != core::kInvalidNoteId) {
        if (is_alias) {
            if (auto u8 = platform::wide_to_utf8(text); u8.has_value()) {
                (void)coordinator_.set_note_display_alias(target_id, *u8);
            }
        } else if (!text.empty()) {
            if (auto u8 = platform::wide_to_utf8(text);
                u8.has_value() && !core::is_blank_utf8(*u8)) {
                (void)coordinator_.rename_temporary_note(target_id, *u8);
            }
        }
    }
}

void MainWindow::handle_drop_files(HDROP hdrop) {
    ScopedDropFinish guard{hdrop};
    if (hdrop == nullptr) {
        return;
    }
    const UINT count = ::DragQueryFileW(hdrop, 0xFFFFFFFFu, nullptr, 0);
    core::NoteId last_opened = core::kInvalidNoteId;
    for (UINT i = 0; i < count; ++i) {
        const UINT len = ::DragQueryFileW(hdrop, i, nullptr, 0);
        if (len == 0) {
            continue;
        }
        std::wstring path(static_cast<std::size_t>(len) + 1u, L'\0');
        const UINT got = ::DragQueryFileW(hdrop, i, path.data(), len + 1u);
        if (got == 0) {
            continue;
        }
        path.resize(static_cast<std::size_t>(got));

        const DWORD attrs = ::GetFileAttributesW(path.c_str());
        if (attrs == INVALID_FILE_ATTRIBUTES || (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            continue;
        }
        if (!has_supported_note_extension(path)) {
            continue;
        }
        const OpenFileOutcome res = coordinator_.open_file_from_wide_path(path);
        if (res.status == OpenFileStatus::Ok || res.status == OpenFileStatus::AlreadyOpen) {
            last_opened = res.note_id;
        }
    }
    if (last_opened != core::kInvalidNoteId) {
        select_note(last_opened);
    }
}

bool MainWindow::translate_shortcut_message(const MSG& msg) {
    if (hwnd_ == nullptr || msg.message != WM_KEYDOWN) {
        return false;
    }
    if (msg.hwnd != hwnd_ && ::IsChild(hwnd_, msg.hwnd) == FALSE) {
        return false;
    }
    if (msg.wParam == VK_ESCAPE) {
        if (dragging_splitter_ != SplitterDragKind::None) {
            cancel_splitter_drag();
            return true;
        }
        if (note_drag_.phase != NoteDragPhase::None) {
            cancel_note_drag();
            return true;
        }
    }
    auto query_key = [&](int vk) -> SHORT {
        return dialog_hooks_.get_key_state ? dialog_hooks_.get_key_state(vk) : ::GetKeyState(vk);
    };
    const bool ctrl = (query_key(VK_CONTROL) & 0x8000) != 0;
    const bool shift = (query_key(VK_SHIFT) & 0x8000) != 0;
    const bool alt = (query_key(VK_MENU) & 0x8000) != 0;
    if (!ctrl || alt) {
        return false;
    }
    const bool is_repeat = (static_cast<std::uintptr_t>(msg.lParam) & (std::uintptr_t{1} << 30)) != 0;
    if (is_repeat) {
        return classify_viewer_zoom_shortcut(msg.wParam, ctrl, shift) != ViewerZoomAction::None;
    }
    return handle_shortcut(msg.wParam, ctrl, shift);
}

bool MainWindow::handle_shortcut(WPARAM vk, bool ctrl, bool shift) {
    if (!ctrl) {
        return false;
    }
    if (const ViewerZoomAction zoom = classify_viewer_zoom_shortcut(vk, ctrl, shift);
        zoom != ViewerZoomAction::None) {
        info_tip_.hide();
        if (zoom == ViewerZoomAction::StepUp) {
            (void)coordinator_.step_viewer_font_size(+1);
        } else if (zoom == ViewerZoomAction::StepDown) {
            (void)coordinator_.step_viewer_font_size(-1);
        } else {
            (void)coordinator_.set_viewer_font_size_dip(core::kDefaultViewerFontSizeDip);
        }
        return true;
    }
    if (!shift) {
        switch (vk) {
            case 'N':
                action_new_temporary_note();
                return true;
            case 'O':
                action_open_file();
                return true;
            case 'S':
                (void)action_save_note(coordinator_.active_note_id());
                return true;
            case 'W':
                (void)action_close_opened_note(coordinator_.active_note_id());
                return true;
            case 'E':
                info_tip_.hide();
                note_pane_.toggle_edit_mode(coordinator_.store());
                if (hwnd_ != nullptr) {
                    ::InvalidateRect(hwnd_, nullptr, FALSE);
                }
                return true;
            case 'B':
                toggle_left_panel();
                return true;
            case 'F':
                info_tip_.hide();
                if (left_panel_collapsed_) {
                    set_left_panel_collapsed(false);
                }
                if (show_left_panel_ && search_bar_.edit_hwnd() != nullptr &&
                    (::GetWindowLongPtrW(search_bar_.edit_hwnd(), GWL_STYLE) & WS_VISIBLE) != 0) {
                    search_bar_.focus_and_select_all();
                }
                return true;
            case VK_OEM_5:  // Ctrl+\ toggles Chapters Panel on .md notes only.
                info_tip_.hide();
                note_pane_.toggle_chapters_collapsed(coordinator_.store());
                return true;
            default:
                return false;
        }
    }

    if (vk == 'S') {
        (void)action_save_note_as(coordinator_.active_note_id());
        return true;
    }
    if (vk == 'L') {
        info_tip_.hide();
        (void)layer_manager_.cycle_mode();
        recompute_layout(true);
        if (hwnd_ != nullptr) {
            ::InvalidateRect(hwnd_, nullptr, FALSE);
        }
        return true;
    }
    return false;
}

LRESULT CALLBACK MainWindow::static_wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    MainWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lparam);
        self = static_cast<MainWindow*>(cs->lpCreateParams);
        ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        if (self != nullptr) {
            self->hwnd_ = hwnd;
            self->layer_manager_.set_hwnd(hwnd);
        }
    } else {
        self = reinterpret_cast<MainWindow*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    if (self != nullptr) {
        return self->wnd_proc(hwnd, msg, wparam, lparam);
    }
    return ::DefWindowProcW(hwnd, msg, wparam, lparam);
}

LRESULT MainWindow::wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    if (taskbar_created_msg_ != 0 && msg == taskbar_created_msg_) {
        (void)layer_manager_.on_explorer_restarted();
        if (coordinator_.tray_enabled()) {
            (void)coordinator_.tray_controller().on_taskbar_created();
        }
        recompute_layout(true);
        ::InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }

    if (single_instance_wakeup_msg_ != 0 && msg == single_instance_wakeup_msg_) {
        restore_or_focus();
        return 0;
    }

    if (coordinator_.tray_controller().is_active() &&
        coordinator_.tray_controller().callback_message() != 0 &&
        msg == coordinator_.tray_controller().callback_message()) {
        const platform::TrayCallbackResult cb =
            platform::TrayController::classify_tray_callback(lparam);
        if (cb == platform::TrayCallbackResult::OpenRequested) {
            restore_or_focus();
        } else if (cb == platform::TrayCallbackResult::ContextMenuRequested) {
            const bool startup_on = coordinator_.is_run_on_startup_enabled();
            int chosen_font_dip = 0;
            const platform::TrayMenuAction action =
                coordinator_.tray_controller().show_context_menu(
                    hwnd, startup_on, layer_manager_.requested_layer(),
                    coordinator_.viewer_font_size_dip(), &chosen_font_dip);
            switch (action) {
                case platform::TrayMenuAction::Open:
                    restore_or_focus();
                    break;
                case platform::TrayMenuAction::SetLayerNormal:
                    apply_tray_layer_mode(core::LayerMode::Normal);
                    break;
                case platform::TrayMenuAction::SetLayerAlwaysOnTop:
                    apply_tray_layer_mode(core::LayerMode::AlwaysOnTop);
                    break;
                case platform::TrayMenuAction::SetLayerDesktopPinned:
                    apply_tray_layer_mode(core::LayerMode::DesktopPinned);
                    break;
                case platform::TrayMenuAction::SetViewerFontSize:
                    if (chosen_font_dip > 0) {
                        (void)coordinator_.set_viewer_font_size_dip(chosen_font_dip);
                    }
                    break;
                case platform::TrayMenuAction::ToggleRunOnStartup:
                    (void)coordinator_.toggle_run_on_startup(hwnd);
                    break;
                case platform::TrayMenuAction::Quit:
                    (void)request_quit();
                    break;
                case platform::TrayMenuAction::None:
                    break;
            }
        }
        return 0;
    }

    if (coordinator_.file_watcher().is_running() &&
        coordinator_.file_watcher().notify_message() != 0 &&
        msg == coordinator_.file_watcher().notify_message()) {
        ::SetTimer(hwnd, kFileWatcherDebounceTimerId, platform::kDefaultFileWatcherDebounceMs,
                   nullptr);
        return 0;
    }

    switch (msg) {
        case WM_CLOSE:
            if (!allow_quit_) {
                if (coordinator_.tray_enabled() && !coordinator_.tray_controller().is_active()) {
                    (void)coordinator_.tray_controller().on_taskbar_created();
                }
                if (coordinator_.tray_controller().is_active()) {
                    (void)coordinator_.flush_pending_temp_saves();
                    layer_manager_.set_visible(false);
                    ::ShowWindow(hwnd, SW_HIDE);
                    return 0;
                }
                (void)request_quit();
                return 0;
            }
            ::DestroyWindow(hwnd);
            return 0;

        case WM_ENDSESSION:
            if (wparam != FALSE) {
                (void)coordinator_.flush_pending_temp_saves();
            }
            return 0;

        case WM_TIMER:
            if (wparam == kTempAutoSaveTimerId) {
                ::KillTimer(hwnd, kTempAutoSaveTimerId);
                temp_auto_save_timer_armed_ = false;
                const bool ok = coordinator_.flush_pending_temp_saves();
                if (!ok && coordinator_.has_pending_temp_saves()) {
                    if (::SetTimer(hwnd, kTempAutoSaveTimerId, kTempAutoSaveRetryMs, nullptr) !=
                        0) {
                        temp_auto_save_timer_armed_ = true;
                    }
                }
                return 0;
            }
            if (wparam == kFileWatcherDebounceTimerId || wparam == kFileWatcherRetryTimerId) {
                ::KillTimer(hwnd, wparam);
                const WatcherProcessResult res =
                    coordinator_.process_file_watcher_events(coordinator_.current_time_ms());
                refresh_watcher_banner();
                coordinator_.refresh_popout_watcher_banners();
                if (res.needs_retry && wparam == kFileWatcherDebounceTimerId) {
                    ::SetTimer(hwnd, kFileWatcherRetryTimerId, 200, nullptr);
                }
                ::InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (note_pane_.handle_timer(wparam)) {
                ::InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            break;

        case WM_DROPFILES:
            handle_drop_files(reinterpret_cast<HDROP>(wparam));
            return 0;

        case WM_COMMAND: {
            if (search_bar_.handle_command(wparam, lparam)) {
                return 0;
            }
            const UINT ctrl_id = LOWORD(wparam);
            const UINT notify = HIWORD(wparam);
            if (ctrl_id == kRenameEditControlId && notify == EN_KILLFOCUS) {
                commit_inline_rename(true);
                return 0;
            }
            if (note_pane_.handle_command(wparam, lparam)) {
                return 0;
            }
            break;
        }

        case WM_CTLCOLOREDIT: {
            HDC hdc = reinterpret_cast<HDC>(wparam);
            ::SetTextColor(hdc, coordinator_.theme().palette.text_primary);
            ::SetBkColor(hdc, coordinator_.theme().palette.list_bg);
            return reinterpret_cast<LRESULT>(brush_list_bg_.get());
        }

        case WM_NCCALCSIZE:
            return handle_nc_calc_size(hwnd, wparam, lparam);

        case WM_NCHITTEST: {
            const bool zoomed = (::IsZoomed(hwnd) != FALSE);
            const Win98ChromeMetrics cm = win98_chrome_metrics(zoomed);
            core::ChromeHitConfig cfg{};
            cfg.resize_border_dip = kResizeBorderDip;
            cfg.caption_height_dip = cm.caption_height_dip;
            cfg.dpi_scale = get_window_dpi_scale(hwnd);
            cfg.maximized = zoomed;
            return handle_nc_hit_test(hwnd, lparam, cfg, interactive_caption_rects_);
        }

        case WM_DPICHANGED: {
            if (lparam == 0) {
                return 0;
            }
            cancel_note_drag();
            abort_splitter_drag_state();
            info_tip_.hide();
            const UINT new_dpi = HIWORD(wparam);
            const float new_scale = (new_dpi != 0u) ? (static_cast<float>(new_dpi) / 96.0f)
                                                    : get_window_dpi_scale(hwnd);
            rebuild_gdi_resources(new_scale);
            reload_titlebar_icon(new_scale);
            search_bar_.set_dpi_scale(new_scale);
            note_pane_.set_dpi_scale(new_scale);
            handle_dpi_changed(hwnd, lparam);
            recompute_layout(true);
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
            info_tip_.hide();
            if (wparam == SIZE_MINIMIZED) {
                return 0;
            }
            recompute_layout(true);
            ::RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW | RDW_NOERASE);
            return 0;

        case WM_MOVE:
            info_tip_.hide();
            break;

        case WM_SHOWWINDOW:
            if (wparam == FALSE) {
                info_tip_.hide();
            }
            break;

        case WM_EXITSIZEMOVE: {
            RECT cr{};
            if (back_dib_ && ::GetClientRect(hwnd, &cr) != FALSE) {
                const int cw = static_cast<int>(cr.right - cr.left);
                const int ch = static_cast<int>(cr.bottom - cr.top);
                if (back_width_ - cw > 256 || back_height_ - ch > 256) {
                    release_back_buffer();
                }
            }
            ::InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }

        case WM_ACTIVATE:
            active_ = (LOWORD(wparam) != WA_INACTIVE);
            if (!active_) {
                suppress_next_rbutton_up_ = false;
                cancel_note_drag();
                info_tip_.hide();
                (void)coordinator_.flush_pending_temp_saves();
            }
            ::InvalidateRect(hwnd, nullptr, FALSE);
            return 0;

        case WM_SETCURSOR:
            if (LOWORD(lparam) == HTCLIENT) {
                if (dragging_splitter_ != SplitterDragKind::None) {
                    ::SetCursor(::LoadCursorW(nullptr, IDC_SIZEWE));
                    return TRUE;
                }
                POINT pt{};
                if (::GetCursorPos(&pt) != FALSE && ::ScreenToClient(hwnd, &pt) != FALSE) {
                    if (wants_splitter_cursor(pt.x, pt.y)) {
                        ::SetCursor(::LoadCursorW(nullptr, IDC_SIZEWE));
                        return TRUE;
                    }
                    if (note_pane_.wants_hand_cursor(coordinator_.store(), pt.x, pt.y)) {
                        ::SetCursor(::LoadCursorW(nullptr, IDC_HAND));
                        return TRUE;
                    }
                }
            }
            break;

        case WM_KEYDOWN:
            if (wparam == VK_ESCAPE) {
                if (dragging_splitter_ != SplitterDragKind::None) {
                    cancel_splitter_drag();
                    return 0;
                }
                if (note_drag_.phase != NoteDragPhase::None) {
                    cancel_note_drag();
                    return 0;
                }
            }
            break;

        case WM_LBUTTONDBLCLK: {
            const int x = static_cast<int>(static_cast<short>(LOWORD(lparam)));
            const int y = static_cast<int>(static_cast<short>(HIWORD(lparam)));
            cancel_note_drag();
            info_tip_.hide();
            if (show_left_panel_ && pt_in_rect(left_splitter_hit_px_, x, y)) {
                commit_inline_rename(true);
                if (left_panel_width_dip_ != core::kDefaultLeftPanelWidthDip) {
                    left_panel_width_dip_ = core::kDefaultLeftPanelWidthDip;
                    recompute_layout(true);
                    ::InvalidateRect(hwnd, nullptr, FALSE);
                    coordinator_.cache_main_window_state(capture_window_state());
                    (void)coordinator_.save_session_manifest();
                }
                return 0;
            }
            if (show_chapters_panel_ && pt_in_rect(chapters_splitter_hit_px_, x, y)) {
                commit_inline_rename(true);
                if (chapters_panel_width_dip_ != core::kDefaultChaptersPanelWidthDip) {
                    chapters_panel_width_dip_ = core::kDefaultChaptersPanelWidthDip;
                    recompute_layout(true);
                    ::InvalidateRect(hwnd, nullptr, FALSE);
                    coordinator_.cache_main_window_state(capture_window_state());
                    (void)coordinator_.save_session_manifest();
                }
                return 0;
            }
            break;
        }

        case WM_LBUTTONDOWN: {
            const int x = static_cast<int>(static_cast<short>(LOWORD(lparam)));
            const int y = static_cast<int>(static_cast<short>(HIWORD(lparam)));
            const bool was_renaming =
                (rename_edit_ != nullptr || renaming_note_id_ != core::kInvalidNoteId);
            suppress_next_rbutton_up_ = false;
            cancel_note_drag();
            info_tip_.hide();
            commit_inline_rename(true);

            if (show_left_panel_ && pt_in_rect(left_splitter_hit_px_, x, y)) {
                dragging_splitter_ = SplitterDragKind::Left;
                splitter_drag_start_x_px_ = x;
                splitter_drag_start_width_dip_ = left_panel_width_dip_;
                splitter_drag_chapters_was_shown_ = show_chapters_panel_;
                ::SetCapture(hwnd);
                return 0;
            }
            if (show_chapters_panel_ && pt_in_rect(chapters_splitter_hit_px_, x, y)) {
                dragging_splitter_ = SplitterDragKind::Chapters;
                splitter_drag_start_x_px_ = x;
                splitter_drag_start_width_dip_ = chapters_panel_width_dip_;
                splitter_drag_chapters_was_shown_ = false;
                ::SetCapture(hwnd);
                return 0;
            }

            pressed_title_button_ = hit_title_button(x, y);
            if (pressed_title_button_ >= 0) {
                ::SetCapture(hwnd);
                ::InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (pt_in_rect(btn_file_px_, x, y)) {
                pressed_file_btn_ = true;
                ::SetCapture(hwnd);
                ::InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (pt_in_rect(btn_view_px_, x, y)) {
                pressed_view_btn_ = true;
                ::SetCapture(hwnd);
                ::InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (search_bar_.handle_lbutton_down(x, y)) {
                return 0;
            }
            if (pt_in_rect(left_list_px_, x, y) && pt_in_rect(btn_new_temp_px_, x, y)) {
                pressed_new_btn_ = true;
                ::SetCapture(hwnd);
                ::InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (const ListRowHit* row = hit_list_row(x, y); row != nullptr) {
                const ListRowHit hit = *row;
                if (hit.note_id != coordinator_.active_note_id() ||
                    note_pane_.note_id() != hit.note_id) {
                    select_note(hit.note_id);
                }
                const std::vector<core::NoteId>& section_ids =
                    hit.is_temp ? filtered_temp_ids_ : filtered_opened_ids_;
                if (!was_renaming && search_query_utf8_.empty() && rename_edit_ == nullptr &&
                    renaming_note_id_ == core::kInvalidNoteId && section_ids.size() > 1u &&
                    hit.index_within_kind < section_ids.size() &&
                    section_ids[hit.index_within_kind] == hit.note_id) {
                    note_drag_ = NoteDragState{};
                    note_drag_.phase = NoteDragPhase::Pending;
                    note_drag_.note_id = hit.note_id;
                    note_drag_.note_kind =
                        hit.is_temp ? core::NoteKind::Temporary : core::NoteKind::Opened;
                    note_drag_.source_index = hit.index_within_kind;
                    note_drag_.start_x_px = x;
                    note_drag_.start_y_px = y;
                }
                return 0;
            }
            if (note_pane_.handle_lbutton_down(coordinator_.store(), x, y)) {
                ::InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            break;
        }

        case WM_RBUTTONDOWN:
            suppress_next_rbutton_up_ = (note_drag_.phase == NoteDragPhase::Active);
            cancel_note_drag();
            info_tip_.hide();
            break;

        case WM_NCRBUTTONUP:
            suppress_next_rbutton_up_ = false;
            break;

        case WM_MBUTTONDOWN:
            cancel_note_drag();
            info_tip_.hide();
            break;

        case WM_MOUSEMOVE: {
            const int x = static_cast<int>(static_cast<short>(LOWORD(lparam)));
            const int y = static_cast<int>(static_cast<short>(HIWORD(lparam)));
            if (!tracking_mouse_leave_) {
                TRACKMOUSEEVENT tme{};
                tme.cbSize = sizeof(tme);
                tme.dwFlags = TME_LEAVE;
                tme.hwndTrack = hwnd;
                if (::TrackMouseEvent(&tme) != FALSE) {
                    tracking_mouse_leave_ = true;
                }
            }
            if (dragging_splitter_ != SplitterDragKind::None) {
                info_tip_.hide();
                update_splitter_drag(x);
                return 0;
            }
            if (note_drag_.phase != NoteDragPhase::None) {
                if ((wparam & MK_LBUTTON) == 0 || !search_query_utf8_.empty() ||
                    rename_edit_ != nullptr || renaming_note_id_ != core::kInvalidNoteId) {
                    cancel_note_drag();
                } else if (note_drag_.phase == NoteDragPhase::Pending) {
                    const int cx_drag = (std::max)(4, ::GetSystemMetrics(SM_CXDRAG));
                    const int cy_drag = (std::max)(4, ::GetSystemMetrics(SM_CYDRAG));
                    if (exceeds_drag_threshold(note_drag_.start_x_px, note_drag_.start_y_px, x, y,
                                               cx_drag, cy_drag)) {
                        note_drag_.phase = NoteDragPhase::Active;
                        ::SetCapture(hwnd);
                        info_tip_.hide();
                        update_note_drag_target(y);
                        if (!is_empty_rect(left_list_px_)) {
                            ::InvalidateRect(hwnd, &left_list_px_, FALSE);
                        }
                        return 0;
                    }
                } else if (note_drag_.phase == NoteDragPhase::Active) {
                    info_tip_.hide();
                    const NoteReorderTarget prev = note_drag_.target;
                    update_note_drag_target(y);
                    if ((note_drag_.target.indicator_y_px != prev.indicator_y_px ||
                         note_drag_.target.is_no_op != prev.is_no_op ||
                         note_drag_.target.target_index_within_kind !=
                             prev.target_index_within_kind) &&
                        !is_empty_rect(left_list_px_)) {
                        ::InvalidateRect(hwnd, &left_list_px_, FALSE);
                    }
                    return 0;
                }
            }
            if (note_pane_.handle_mouse_move(coordinator_.store(), x, y)) {
                info_tip_.hide();
                ::InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (::GetCapture() == nullptr) {
                update_hover_tooltip(x, y);
            } else {
                info_tip_.hide();
            }
            break;
        }

        case WM_MOUSELEAVE:
            tracking_mouse_leave_ = false;
            info_tip_.hide();
            return 0;

        case WM_LBUTTONUP: {
            const int x = static_cast<int>(static_cast<short>(LOWORD(lparam)));
            const int y = static_cast<int>(static_cast<short>(HIWORD(lparam)));
            if (dragging_splitter_ != SplitterDragKind::None) {
                const SplitterDragKind kind = dragging_splitter_;
                const int prev_width = splitter_drag_start_width_dip_;
                dragging_splitter_ = SplitterDragKind::None;
                splitter_drag_chapters_was_shown_ = false;
                if (::GetCapture() == hwnd) {
                    ::ReleaseCapture();
                }
                recompute_layout(true);
                const int final_width = (kind == SplitterDragKind::Left)
                                            ? left_panel_width_dip_
                                            : chapters_panel_width_dip_;
                if (final_width != prev_width) {
                    coordinator_.cache_main_window_state(capture_window_state());
                    (void)coordinator_.save_session_manifest();
                }
                ::InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (pressed_title_button_ >= 0) {
                const int idx = pressed_title_button_;
                pressed_title_button_ = -1;
                ::ReleaseCapture();
                if (hit_title_button(x, y) == idx) {
                    trigger_title_button(static_cast<TitleButtonId>(idx));
                } else {
                    ::InvalidateRect(hwnd, nullptr, FALSE);
                }
                return 0;
            }
            if (pressed_file_btn_) {
                pressed_file_btn_ = false;
                ::ReleaseCapture();
                ::InvalidateRect(hwnd, nullptr, FALSE);
                if (pt_in_rect(btn_file_px_, x, y)) {
                    show_file_menu();
                }
                return 0;
            }
            if (pressed_view_btn_) {
                pressed_view_btn_ = false;
                ::ReleaseCapture();
                ::InvalidateRect(hwnd, nullptr, FALSE);
                if (pt_in_rect(btn_view_px_, x, y)) {
                    show_view_menu();
                }
                return 0;
            }
            if (search_bar_.handle_lbutton_up(x, y)) {
                return 0;
            }
            if (pressed_new_btn_) {
                pressed_new_btn_ = false;
                ::ReleaseCapture();
                ::InvalidateRect(hwnd, nullptr, FALSE);
                if (pt_in_rect(left_list_px_, x, y) && pt_in_rect(btn_new_temp_px_, x, y)) {
                    action_new_temporary_note();
                }
                return 0;
            }
            if (note_drag_.phase == NoteDragPhase::Pending) {
                note_drag_ = NoteDragState{};
                return 0;
            }
            if (note_drag_.phase == NoteDragPhase::Active) {
                update_note_drag_target(y);
                const core::NoteId dragged_id = note_drag_.note_id;
                const NoteReorderTarget final_target = note_drag_.target;
                note_drag_ = NoteDragState{};
                if (::GetCapture() == hwnd) {
                    ::ReleaseCapture();
                }
                if (!final_target.is_no_op && search_query_utf8_.empty() &&
                    coordinator_.store().reorder_note(dragged_id,
                                                      final_target.target_index_within_kind)) {
                    (void)coordinator_.save_session_manifest();
                } else if (!is_empty_rect(left_list_px_)) {
                    ::InvalidateRect(hwnd, &left_list_px_, FALSE);
                }
                return 0;
            }
            if (note_pane_.handle_lbutton_up(coordinator_.store(), x, y)) {
                ::InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            break;
        }

        case WM_RBUTTONUP: {
            if (suppress_next_rbutton_up_) {
                suppress_next_rbutton_up_ = false;
                return 0;
            }
            const int x = static_cast<int>(static_cast<short>(LOWORD(lparam)));
            const int y = static_cast<int>(static_cast<short>(HIWORD(lparam)));
            info_tip_.hide();
            if (const ListRowHit* row = hit_list_row(x, y); row != nullptr) {
                const core::NoteId nid = row->note_id;
                const bool is_temp = row->is_temp;
                select_note(nid);
                POINT pt{x, y};
                ::ClientToScreen(hwnd, &pt);
                show_note_context_menu(nid, is_temp, pt.x, pt.y);
                return 0;
            }
            break;
        }

        case WM_MOUSEWHEEL: {
            info_tip_.hide();
            POINT pt{static_cast<int>(static_cast<short>(LOWORD(lparam))),
                     static_cast<int>(static_cast<short>(HIWORD(lparam)))};
            ::ScreenToClient(hwnd, &pt);
            const int delta = GET_WHEEL_DELTA_WPARAM(wparam);
            if (pt_in_rect(left_list_px_, pt.x, pt.y)) {
                if (renaming_note_id_ != core::kInvalidNoteId || rename_edit_ != nullptr) {
                    commit_inline_rename(true);
                }
                const float scale = get_window_dpi_scale(hwnd);
                const int step = dip_to_px(36.0f, scale);
                left_scroll_y_px_ -= (delta / WHEEL_DELTA) * step;
                recompute_left_panel_layout(scale);
                if (note_drag_.phase == NoteDragPhase::Active) {
                    update_note_drag_target(pt.y);
                }
                ::InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (note_pane_.handle_mouse_wheel(coordinator_.store(), pt.x, pt.y, delta)) {
                ::InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            break;
        }

        case WM_CAPTURECHANGED:
            info_tip_.hide();
            if (dragging_splitter_ != SplitterDragKind::None) {
                cancel_splitter_drag();
            }
            if (note_drag_.phase != NoteDragPhase::None) {
                cancel_note_drag();
            }
            pressed_title_button_ = -1;
            pressed_file_btn_ = false;
            pressed_view_btn_ = false;
            pressed_new_btn_ = false;
            search_bar_.handle_capture_changed();
            note_pane_.handle_capture_changed();
            ::InvalidateRect(hwnd, nullptr, FALSE);
            return 0;

        case WM_ERASEBKGND:
            return 1;

        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC dc = ::BeginPaint(hwnd, &ps);
            paint_to_dc(dc);
            ::EndPaint(hwnd, &ps);
            return 0;
        }

        case WM_DESTROY:
            suppress_next_rbutton_up_ = false;
            cancel_note_drag();
            abort_splitter_drag_state();
            if (!quit_state_cached_) {
                coordinator_.cache_main_window_state(capture_window_state());
            }
            coordinator_.unregister_main_window(this);
            ::KillTimer(hwnd, kFileWatcherDebounceTimerId);
            ::KillTimer(hwnd, kFileWatcherRetryTimerId);
            ::KillTimer(hwnd, kTempAutoSaveTimerId);
            temp_auto_save_timer_armed_ = false;
            if (store_sub_id_ != core::kInvalidSubscriptionId) {
                coordinator_.store().unsubscribe(store_sub_id_);
                store_sub_id_ = core::kInvalidSubscriptionId;
            }
            commit_inline_rename(false);
            info_tip_.destroy();
            tracking_mouse_leave_ = false;
            note_pane_.destroy();
            search_bar_.destroy();
            layer_manager_.set_visible(false);
            hwnd_ = nullptr;
            if (allow_quit_) {
                ::PostQuitMessage(0);
            }
            return 0;

        default:
            break;
    }

    return ::DefWindowProcW(hwnd, msg, wparam, lparam);
}

}  // namespace pin_notes::ui
