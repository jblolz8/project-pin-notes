#include "ui/PopOutWindow.hpp"

#include "platform/Utf8Win32.hpp"
#include "resource.h"
#include "ui/AppCoordinator.hpp"
#include "ui/BorderlessChrome.hpp"
#include "ui/NoteDialogActions.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

namespace pin_notes::ui {

namespace {

constexpr int kResizeBorderDip = 6;
constexpr int kMinPopOutWidthDip = 300;
constexpr int kMinPopOutHeightDip = 220;

bool contains_px(const core::RectPx& r, int x, int y) noexcept {
    return r.width > 0 && r.height > 0 && x >= r.x && x < r.x + r.width &&
           y >= r.y && y < r.y + r.height;
}

bool pt_in_rect(const RECT& rc, int x, int y) noexcept {
    return rc.right > rc.left && rc.bottom > rc.top &&
           x >= rc.left && x < rc.right && y >= rc.top && y < rc.bottom;
}

std::wstring build_popout_caption(const core::NoteRecord* rec) {
    if (rec == nullptr) {
        return L"Pin Notes";
    }
    std::wstring caption;
    if (auto conv = platform::utf8_to_wide(core::format_note_full_display_title(*rec));
        conv.has_value() && !conv->empty()) {
        caption = std::move(*conv);
    } else {
        caption = L"Pin Notes";
    }
    if (rec->sync.dirty) {
        caption += L" *";
    }
    if (rec->sync.missing) {
        caption += L" [Missing]";
    }
    return caption;
}

}  // namespace

PopOutWindow::PopOutWindow(AppCoordinator& coordinator)
    : coordinator_(coordinator),
      taskbar_created_msg_(::RegisterWindowMessageW(L"TaskbarCreated")) {
    (void)surface_.rebuild_gdi_resources(coordinator_.theme(), coordinator_.font_loader(), 1.0f);
}

PopOutWindow::~PopOutWindow() noexcept {
    destroy();
}

bool PopOutWindow::create(HINSTANCE instance,
                          core::NoteId note_id,
                          const core::PopOutWindowState* initial_state,
                          bool show_window,
                          int cmd_show) {
    destroy();
    if (note_id == core::kInvalidNoteId || coordinator_.store().find(note_id) == nullptr) {
        return false;
    }

    instance_ = (instance != nullptr) ? instance : ::GetModuleHandleW(nullptr);
    note_id_ = note_id;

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
    surface_.set_fallback_small_icon(class_small);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    wc.lpfnWndProc = &PopOutWindow::static_wnd_proc;
    wc.hInstance = instance_;
    wc.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = class_big;
    wc.hIconSm = class_small;
    wc.hbrBackground = nullptr;
    wc.lpszClassName = kWindowClassName;

    if (::RegisterClassExW(&wc) == 0 && ::GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        note_id_ = core::kInvalidNoteId;
        return false;
    }

    const core::PopOutWindowState defaults{};
    const core::PopOutWindowState& state = (initial_state != nullptr) ? *initial_state : defaults;
    chapters_panel_width_dip_ =
        core::clamp_chapters_panel_width_dip(state.chapters_panel_width_dip);
    dragging_chapters_splitter_ = false;
    const int init_w = std::max(kMinPopOutWidthDip, state.bounds.width);
    const int init_h = std::max(kMinPopOutHeightDip, state.bounds.height);
    const int init_x = state.bounds.x;
    const int init_y = state.bounds.y;
    last_bounds_ = core::WindowBounds{init_x, init_y, init_w, init_h};

    cached_caption_ = build_popout_caption(coordinator_.store().find(note_id_));

    // Strictly 0 ExStyle: NEVER WS_EX_ACCEPTFILES and NEVER DragAcceptFiles (PRODUCT_SPEC.md §2.3).
    const DWORD style = WS_POPUP | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_SYSMENU |
                        WS_CLIPCHILDREN;
    hwnd_ = ::CreateWindowExW(0, kWindowClassName, cached_caption_.c_str(), style, init_x, init_y,
                              init_w, init_h, nullptr, nullptr, instance_, this);
    if (hwnd_ == nullptr) {
        note_id_ = core::kInvalidNoteId;
        return false;
    }
    last_bounds_ = capture_normal_window_bounds(hwnd_);

    ::SendMessageW(hwnd_, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(class_big));
    ::SendMessageW(hwnd_, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(class_small));

    const float initial_scale = get_window_dpi_scale(hwnd_);
    (void)surface_.rebuild_gdi_resources(coordinator_.theme(), coordinator_.font_loader(),
                                         initial_scale);
    surface_.reload_titlebar_icon(instance_, initial_scale);
    (void)surface_.ensure_dc_render_target(coordinator_.d2d_factory());

    (void)info_tip_.create(instance_, &coordinator_.font_loader(), &coordinator_.theme());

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
    note_pane_.set_callbacks(std::move(pane_cbs));
    note_pane_.set_chapters_collapsed(state.chapters_collapsed);

    store_sub_id_ = coordinator_.store().subscribe([this](const core::NoteEvent& ev) {
        handle_store_event(ev);
    });

    note_pane_.bind_note(coordinator_.store(), note_id_);
    layer_manager_.set_hwnd(hwnd_);
    refresh_watcher_banner();
    layer_manager_.set_visible(false);
    (void)layer_manager_.apply_mode(state.layer);
    recompute_layout(false);
    if (show_window) {
        const bool desktop_no_activate =
            (state.layer == core::LayerMode::DesktopPinned) &&
            (cmd_show == SW_SHOWNORMAL || cmd_show == SW_SHOW || cmd_show == SW_SHOWDEFAULT);
        ::ShowWindow(hwnd_, desktop_no_activate ? SW_SHOWNOACTIVATE : cmd_show);
        active_ = !desktop_no_activate && (::GetForegroundWindow() == hwnd_);
        ::UpdateWindow(hwnd_);
        layer_manager_.set_visible(::IsWindowVisible(hwnd_) != FALSE);
        if (state.layer == core::LayerMode::DesktopPinned && layer_manager_.desktop_attached()) {
            ::SetWindowPos(hwnd_, HWND_BOTTOM, 0, 0, 0, 0,
                           SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        }
        ::InvalidateRect(hwnd_, nullptr, FALSE);
    }

    return true;
}

void PopOutWindow::destroy() noexcept {
    DispatchGuard guard(*this);
    if (store_sub_id_ != core::kInvalidSubscriptionId) {
        coordinator_.store().unsubscribe(store_sub_id_);
        store_sub_id_ = core::kInvalidSubscriptionId;
    }
    info_tip_.destroy();
    abort_splitter_drag_state();
    tracking_mouse_leave_ = false;
    note_pane_.destroy();
    if (hwnd_ != nullptr && ::IsWindow(hwnd_) != FALSE) {
        last_bounds_ = capture_normal_window_bounds(hwnd_);
        ::DestroyWindow(hwnd_);
    }
    hwnd_ = nullptr;
    surface_.release_all_render_resources();
}

void PopOutWindow::focus_existing() {
    if (hwnd_ == nullptr || ::IsWindow(hwnd_) == FALSE) {
        return;
    }
    // Keep intentionally hidden test windows invisible.
    if (::IsWindowVisible(hwnd_) == FALSE) {
        return;
    }

    const bool is_desktop_pinned =
        (layer_manager_.requested_layer() == core::LayerMode::DesktopPinned);
    if (is_desktop_pinned) {
        if (::IsIconic(hwnd_) != FALSE) {
            if (!layer_manager_.desktop_attached()) {
                layer_manager_.set_visible(::IsWindowVisible(hwnd_) != FALSE);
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

bool PopOutWindow::shows_chapters_panel() const noexcept {
    return note_pane_.shows_chapters_panel(coordinator_.store());
}

void PopOutWindow::refresh_watcher_banner() {
    const platform::FileWatcherStatus st = coordinator_.file_watcher().status();
    note_pane_.set_watcher_warning(std::wstring(format_watcher_warning(st)));
}

void PopOutWindow::set_dialog_hooks(PopOutDialogHooks hooks) {
    dialog_hooks_ = std::move(hooks);
}

void PopOutWindow::refresh_viewer_typography() noexcept {
    info_tip_.hide();
    note_pane_.refresh_typography();
    if (hwnd_ != nullptr && ::IsWindow(hwnd_) != FALSE) {
        recompute_layout(true);
        ::InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

core::PopOutWindowState PopOutWindow::capture_window_state() const noexcept {
    core::PopOutWindowState st{};
    st.note_id = note_id_;
    st.layer = layer_manager_.requested_layer();
    st.bounds = (hwnd_ != nullptr && ::IsWindow(hwnd_) != FALSE)
                    ? capture_normal_window_bounds(hwnd_)
                    : last_bounds_;
    st.chapters_collapsed = note_pane_.chapters_collapsed();
    const int committed_chap = dragging_chapters_splitter_
                                   ? splitter_drag_start_width_dip_
                                   : chapters_panel_width_dip_;
    st.chapters_panel_width_dip = core::clamp_chapters_panel_width_dip(committed_chap);
    return st;
}

void PopOutWindow::recompute_layout(bool defer_children, bool rebuild_view_layout) {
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
    core::PopOutWindowLayout layout = compute_win98_popout_layout(
        client_dip, fmt, chap_vis, zoomed, static_cast<float>(chapters_panel_width_dip_));

    if (dragging_chapters_splitter_ && !layout.show_chapters_panel) {
        abort_splitter_drag_state();
        rebuild_view_layout = true;
        layout = compute_win98_popout_layout(
            client_dip, fmt, chap_vis, zoomed, static_cast<float>(chapters_panel_width_dip_));
    }

    const RECT middle_panel_rect_px = to_win_rect(layout.middle_panel, scale);
    const RECT chapters_panel_rect_px =
        layout.show_chapters_panel ? to_win_rect(layout.chapters_panel, scale) : RECT{};

    show_chapters_panel_ = layout.show_chapters_panel;
    chapters_splitter_hit_px_ =
        layout.show_chapters_panel
            ? compute_splitter_hit_rect_px(
                  layout.chapters_splitter, scale,
                  std::max<int>(0, static_cast<int>(middle_panel_rect_px.right) - 2),
                  std::min<int>(width, static_cast<int>(chapters_panel_rect_px.left) + 2))
            : RECT{};

    // Title bar buttons (eXperience11 Classic: uniform 16x14 icon buttons).
    caption_buttons_ = compute_win98_caption_buttons(
        layout.title_bar, core::SizePx{width, height}, scale, zoomed, kResizeBorderDip,
        layer_manager_.requested_layer());
    for (std::size_t i = 0; i < caption_buttons_.size(); ++i) {
        interactive_caption_rects_[i] = caption_buttons_[i].rect;
    }

    HDWP hdwp = defer_children ? ::BeginDeferWindowPos(1) : nullptr;
    hdwp = note_pane_.update_layout(coordinator_.store(), layout.middle_panel,
                                    layout.chapters_panel, layout.show_chapters_panel, scale, hdwp,
                                    rebuild_view_layout);
    note_pane_.commit_deferred_layout(hdwp);
}

void PopOutWindow::update_window_title() noexcept {
    if (hwnd_ == nullptr || ::IsWindow(hwnd_) == FALSE) {
        return;
    }
    std::wstring next_caption = build_popout_caption(coordinator_.store().find(note_id_));
    if (next_caption != cached_caption_) {
        cached_caption_ = std::move(next_caption);
        ::SetWindowTextW(hwnd_, cached_caption_.c_str());
    }
}

void PopOutWindow::handle_store_event(const core::NoteEvent& ev) {
    if (ev.kind == core::NoteEventKind::NoteListReordered) {
        return;
    }
    DispatchGuard guard(*this);
    if (ev.note_id != note_id_) {
        return;
    }

    if (ev.kind == core::NoteEventKind::NoteDeleted ||
        ev.kind == core::NoteEventKind::NoteClosed) {
        destroy();
        return;
    }

    if (ev.kind != core::NoteEventKind::NoteContentChanged) {
        info_tip_.hide();
    }
    note_pane_.on_note_store_event(coordinator_.store(), ev);
    if (note_pane_.note_id() == core::kInvalidNoteId) {
        destroy();
        return;
    }

    update_window_title();
    if (hwnd_ != nullptr) {
        if (ev.kind != core::NoteEventKind::NoteContentChanged) {
            recompute_layout(true);
        } else if (note_pane_.is_edit_mode()) {
            note_pane_.refresh_editor_margins();
        }
        ::InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void PopOutWindow::paint_to_dc(HDC target_dc) {
    RECT cr{};
    if (hwnd_ == nullptr || target_dc == nullptr || ::GetClientRect(hwnd_, &cr) == FALSE) {
        return;
    }
    const int width = static_cast<int>(cr.right - cr.left);
    const int height = static_cast<int>(cr.bottom - cr.top);
    if (width <= 0 || height <= 0) {
        return;
    }

    const bool use_back = surface_.ensure_back_buffer(target_dc, width, height);
    HDC dc = use_back ? surface_.back_dc() : target_dc;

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
    const core::PopOutWindowLayout layout = compute_win98_popout_layout(
        client_dip, fmt, chap_vis, zoomed, static_cast<float>(chapters_panel_width_dip_));

    // 1. Base Win98 #D4D0C8 chrome fill.
    ::FillRect(dc, &cr, surface_.brush_chrome());

    // 2. Title bar + icon + Layer Mode & system buttons.
    surface_.paint_title_bar(dc, layout.title_bar, scale, active_, zoomed, cached_caption_,
                             caption_buttons_, pressed_title_button_,
                             coordinator_.theme().palette);

    // 3. Embedded NotePaneView (Middle Panel + .md-only Chapters Panel).
    ID2D1DCRenderTarget* dc_rt = surface_.ensure_dc_render_target(coordinator_.d2d_factory());
    HRESULT d2d_hr = note_pane_.paint(dc, dc_rt, coordinator_.store());
    if (d2d_hr == static_cast<HRESULT>(D2DERR_RECREATE_TARGET)) {
        surface_.reset_dc_render_target();
        dc_rt = surface_.ensure_dc_render_target(coordinator_.d2d_factory());
        (void)note_pane_.paint(dc, dc_rt, coordinator_.store());
    }

    // 3b. Classic Win98 etched splitter grip on visible Chapters splitter.
    if (layout.show_chapters_panel && !layout.chapters_splitter.empty()) {
        draw_win98_splitter_grip(dc, to_win_rect(layout.chapters_splitter, scale),
                                 surface_.pen_hi(), surface_.pen_sh());
    }

    // 4. Outer 2px raised 3D eXperience11 Classic window frame when not maximized.
    if (!zoomed) {
        draw_classic_window_frame(dc, cr, surface_.pen_face(), surface_.pen_hi(),
                                  surface_.pen_sh(), surface_.pen_frame_dark());
    }

    if (use_back) {
        ::BitBlt(target_dc, 0, 0, width, height, dc, 0, 0, SRCCOPY);
    }
}

int PopOutWindow::hit_title_button(int x_px, int y_px) const noexcept {
    for (std::size_t i = 0; i < caption_buttons_.size(); ++i) {
        if (contains_px(caption_buttons_[i].rect, x_px, y_px)) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

bool PopOutWindow::wants_splitter_cursor(int x_px, int y_px) const noexcept {
    return show_chapters_panel_ && pt_in_rect(chapters_splitter_hit_px_, x_px, y_px);
}

void PopOutWindow::update_splitter_drag(int x_px) {
    if (!dragging_chapters_splitter_ || hwnd_ == nullptr) {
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
    const int clamped = compute_splitter_drag_width_dip(
        width_px, scale, zoomed, splitter_drag_start_x_px_, x_px,
        splitter_drag_start_width_dip_, -1.0f, 0.0f, core::kMinChaptersPanelWidthDip,
        core::kMaxChaptersPanelWidthDip);
    if (clamped != chapters_panel_width_dip_) {
        chapters_panel_width_dip_ = clamped;
        recompute_layout(true, /*rebuild_view_layout=*/false);
        ::InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

bool PopOutWindow::abort_splitter_drag_state() noexcept {
    if (!dragging_chapters_splitter_) {
        return false;
    }
    const int restore_width = splitter_drag_start_width_dip_;
    dragging_chapters_splitter_ = false;
    chapters_panel_width_dip_ = core::clamp_chapters_panel_width_dip(restore_width);
    if (hwnd_ != nullptr && ::GetCapture() == hwnd_) {
        ::ReleaseCapture();
    }
    return true;
}

void PopOutWindow::cancel_splitter_drag() {
    if (!abort_splitter_drag_state()) {
        return;
    }
    if (hwnd_ != nullptr) {
        recompute_layout(true);
        ::InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

void PopOutWindow::update_hover_tooltip(int x_px, int y_px) {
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
            static_cast<std::size_t>(btn_idx), zoomed, L"Close Pop-Out");
        info_tip_.update_hover(hwnd_, btn_idx, anchor, tip_text, scale);
        return;
    }

    if (const auto pane_tip = note_pane_.hit_test_tooltip(coordinator_.store(), x_px, y_px);
        pane_tip.has_value()) {
        info_tip_.update_hover(hwnd_, pane_tip->zone_id, pane_tip->anchor_client_rc,
                               pane_tip->text, scale);
        return;
    }

    info_tip_.hide();
}

void PopOutWindow::trigger_title_button(TitleButtonId id) {
    if (hwnd_ == nullptr) {
        return;
    }
    const core::LayerMode prev_layer = layer_manager_.requested_layer();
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
            return;
        case TitleButtonId::Count:
            break;
    }
    recompute_layout(true);
    ::InvalidateRect(hwnd_, nullptr, FALSE);
    if (layer_manager_.requested_layer() != prev_layer) {
        (void)coordinator_.save_manifest_only();
    }
}

void PopOutWindow::request_close() {
    if (hwnd_ != nullptr && ::IsWindow(hwnd_) != FALSE) {
        ::DestroyWindow(hwnd_);
    }
}

bool PopOutWindow::action_save_note() {
    const SaveDialogCallbacks callbacks{&dialog_hooks_.prompt_confirm_yes_no,
                                        &dialog_hooks_.pick_save_file};
    return execute_save_note_action(hwnd_, coordinator_, note_id_, callbacks);
}

bool PopOutWindow::action_save_note_as() {
    const SaveDialogCallbacks callbacks{&dialog_hooks_.prompt_confirm_yes_no,
                                        &dialog_hooks_.pick_save_file};
    return execute_save_note_as_action(hwnd_, coordinator_, note_id_, callbacks);
}

bool PopOutWindow::translate_shortcut_message(const MSG& msg) {
    if (hwnd_ == nullptr || msg.message != WM_KEYDOWN) {
        return false;
    }
    if (msg.hwnd != hwnd_ && ::IsChild(hwnd_, msg.hwnd) == FALSE) {
        return false;
    }
    if (msg.wParam == VK_ESCAPE && dragging_chapters_splitter_) {
        cancel_splitter_drag();
        return true;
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

bool PopOutWindow::handle_shortcut(WPARAM vk, bool ctrl, bool shift) {
    DispatchGuard guard(*this);
    if (!ctrl || hwnd_ == nullptr) {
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
            case 'S':
                (void)action_save_note();
                return true;
            case 'W':
                request_close();
                return true;
            case 'E':
                info_tip_.hide();
                note_pane_.toggle_edit_mode(coordinator_.store());
                if (hwnd_ != nullptr) {
                    ::InvalidateRect(hwnd_, nullptr, FALSE);
                }
                return true;
            case VK_OEM_5: {  // Ctrl+\ toggles Chapters Panel on .md notes only.
                info_tip_.hide();
                const bool prev_chapters = note_pane_.chapters_collapsed();
                note_pane_.toggle_chapters_collapsed(coordinator_.store());
                if (note_pane_.chapters_collapsed() != prev_chapters) {
                    (void)coordinator_.save_manifest_only();
                }
                return true;
            }
            default:
                return false;
        }
    }

    if (vk == 'S') {
        (void)action_save_note_as();
        return true;
    }
    if (vk == 'L') {
        info_tip_.hide();
        const core::LayerMode prev_layer = layer_manager_.requested_layer();
        (void)layer_manager_.cycle_mode();
        recompute_layout(true);
        if (hwnd_ != nullptr) {
            ::InvalidateRect(hwnd_, nullptr, FALSE);
        }
        if (layer_manager_.requested_layer() != prev_layer) {
            (void)coordinator_.save_manifest_only();
        }
        return true;
    }
    return false;
}

LRESULT CALLBACK PopOutWindow::static_wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    PopOutWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lparam);
        self = static_cast<PopOutWindow*>(cs->lpCreateParams);
        ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        if (self != nullptr) {
            self->hwnd_ = hwnd;
            self->layer_manager_.set_hwnd(hwnd);
        }
    } else {
        self = reinterpret_cast<PopOutWindow*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    if (self != nullptr) {
        DispatchGuard guard(*self);
        const LRESULT res = self->wnd_proc(hwnd, msg, wparam, lparam);
        if (msg == WM_NCDESTROY) {
            ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        }
        return res;
    }
    return ::DefWindowProcW(hwnd, msg, wparam, lparam);
}

LRESULT PopOutWindow::wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    if (taskbar_created_msg_ != 0 && msg == taskbar_created_msg_) {
        (void)layer_manager_.on_explorer_restarted();
        recompute_layout(true);
        ::InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }

    switch (msg) {
        case WM_ENDSESSION:
            if (wparam != FALSE) {
                (void)coordinator_.flush_pending_temp_saves();
                (void)coordinator_.save_session_manifest();
            }
            return 0;

        case WM_CLOSE:
            // Close destroys ONLY this Pop-Out window (never deletes note or closes MainWindow).
            ::DestroyWindow(hwnd);
            return 0;

        case WM_COMMAND:
            if (note_pane_.handle_command(wparam, lparam)) {
                return 0;
            }
            break;

        case WM_TIMER:
            if (note_pane_.handle_timer(wparam)) {
                ::InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            break;

        case WM_CTLCOLOREDIT: {
            HDC hdc = reinterpret_cast<HDC>(wparam);
            ::SetTextColor(hdc, coordinator_.theme().palette.text_primary);
            ::SetBkColor(hdc, coordinator_.theme().palette.surface);
            return reinterpret_cast<LRESULT>(surface_.brush_surface());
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
            abort_splitter_drag_state();
            info_tip_.hide();
            const UINT new_dpi = HIWORD(wparam);
            const float new_scale = (new_dpi != 0u) ? (static_cast<float>(new_dpi) / 96.0f)
                                                    : get_window_dpi_scale(hwnd);
            (void)surface_.rebuild_gdi_resources(coordinator_.theme(), coordinator_.font_loader(),
                                                 new_scale);
            surface_.reload_titlebar_icon(instance_, new_scale);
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
                mmi->ptMinTrackSize.x = dip_to_px(static_cast<float>(kMinPopOutWidthDip), scale);
                mmi->ptMinTrackSize.y = dip_to_px(static_cast<float>(kMinPopOutHeightDip), scale);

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
            if (::GetClientRect(hwnd, &cr) != FALSE) {
                surface_.trim_back_buffer_if_oversized(static_cast<int>(cr.right - cr.left),
                                                       static_cast<int>(cr.bottom - cr.top));
            }
            const core::WindowBounds cur_bounds = capture_normal_window_bounds(hwnd);
            if (cur_bounds != last_bounds_) {
                last_bounds_ = cur_bounds;
                (void)coordinator_.save_manifest_only();
            }
            ::InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }

        case WM_ACTIVATE:
            active_ = (LOWORD(wparam) != WA_INACTIVE);
            if (!active_) {
                info_tip_.hide();
                (void)coordinator_.flush_pending_temp_saves();
            }
            ::InvalidateRect(hwnd, nullptr, FALSE);
            return 0;

        case WM_SETCURSOR:
            if (LOWORD(lparam) == HTCLIENT) {
                if (dragging_chapters_splitter_) {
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
            if (wparam == VK_ESCAPE && dragging_chapters_splitter_) {
                cancel_splitter_drag();
                return 0;
            }
            break;

        case WM_LBUTTONDBLCLK: {
            const int x = static_cast<int>(static_cast<short>(LOWORD(lparam)));
            const int y = static_cast<int>(static_cast<short>(HIWORD(lparam)));
            info_tip_.hide();
            if (show_chapters_panel_ && pt_in_rect(chapters_splitter_hit_px_, x, y)) {
                if (chapters_panel_width_dip_ != core::kDefaultChaptersPanelWidthDip) {
                    chapters_panel_width_dip_ = core::kDefaultChaptersPanelWidthDip;
                    recompute_layout(true);
                    ::InvalidateRect(hwnd, nullptr, FALSE);
                    (void)coordinator_.save_manifest_only();
                }
                return 0;
            }
            break;
        }

        case WM_LBUTTONDOWN: {
            const int x = static_cast<int>(static_cast<short>(LOWORD(lparam)));
            const int y = static_cast<int>(static_cast<short>(HIWORD(lparam)));
            info_tip_.hide();
            if (show_chapters_panel_ && pt_in_rect(chapters_splitter_hit_px_, x, y)) {
                dragging_chapters_splitter_ = true;
                splitter_drag_start_x_px_ = x;
                splitter_drag_start_width_dip_ = chapters_panel_width_dip_;
                ::SetCapture(hwnd);
                return 0;
            }
            pressed_title_button_ = hit_title_button(x, y);
            if (pressed_title_button_ >= 0) {
                ::SetCapture(hwnd);
                ::InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (note_pane_.handle_lbutton_down(coordinator_.store(), x, y)) {
                ::InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            break;
        }

        case WM_RBUTTONDOWN:
        case WM_MBUTTONDOWN:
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
            if (dragging_chapters_splitter_) {
                info_tip_.hide();
                update_splitter_drag(x);
                return 0;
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
            if (dragging_chapters_splitter_) {
                const int prev_width = splitter_drag_start_width_dip_;
                dragging_chapters_splitter_ = false;
                if (::GetCapture() == hwnd) {
                    ::ReleaseCapture();
                }
                recompute_layout(true);
                if (chapters_panel_width_dip_ != prev_width) {
                    (void)coordinator_.save_manifest_only();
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
            const bool prev_chapters = note_pane_.chapters_collapsed();
            if (note_pane_.handle_lbutton_up(coordinator_.store(), x, y)) {
                if (note_pane_.chapters_collapsed() != prev_chapters) {
                    (void)coordinator_.save_manifest_only();
                }
                ::InvalidateRect(hwnd, nullptr, FALSE);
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
            if (note_pane_.handle_mouse_wheel(coordinator_.store(), pt.x, pt.y, delta)) {
                ::InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            break;
        }

        case WM_CAPTURECHANGED:
            info_tip_.hide();
            if (dragging_chapters_splitter_) {
                cancel_splitter_drag();
            }
            pressed_title_button_ = -1;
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

        case WM_DESTROY: {
            abort_splitter_drag_state();
            last_bounds_ = capture_normal_window_bounds(hwnd);
            if (store_sub_id_ != core::kInvalidSubscriptionId) {
                coordinator_.store().unsubscribe(store_sub_id_);
                store_sub_id_ = core::kInvalidSubscriptionId;
            }
            info_tip_.destroy();
            tracking_mouse_leave_ = false;
            note_pane_.destroy();
            layer_manager_.set_visible(false);
            hwnd_ = nullptr;
            surface_.release_all_render_resources();
            const core::NoteId closed_id = note_id_;
            // Moves ownership into coordinator's retired graveyard (never deletes `this` inline).
            coordinator_.notify_popout_destroyed(closed_id, this);
            return 0;
        }

        default:
            break;
    }

    return ::DefWindowProcW(hwnd, msg, wparam, lparam);
}

}  // namespace pin_notes::ui
