#include "ui/NotePaneView.hpp"

#include "platform/Clipboard.hpp"
#include "platform/Utf8Win32.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace pin_notes::ui {

namespace {

constexpr float kHeaderHeightDip = 28.0f;
constexpr float kBannerHeightDip = 28.0f;
constexpr float kScrollbarWidthDip = 16.0f;
constexpr float kChapterMinRowHeightDip = 22.0f;
constexpr float kChapterHeaderHeightDip = 24.0f;
constexpr float kWheelScrollStepDip = 48.0f;
constexpr UINT kCodeCopyFeedbackMs = 1200u;

float sanitize_dpi(float dpi_scale) noexcept {
    return (std::isfinite(dpi_scale) && dpi_scale > 0.0f) ? dpi_scale : 1.0f;
}

bool pt_in_rect(const RECT& rc, int x, int y) noexcept {
    return rc.right > rc.left && rc.bottom > rc.top &&
           x >= rc.left && x < rc.right && y >= rc.top && y < rc.bottom;
}

bool is_empty_rect(const RECT& rc) noexcept {
    return rc.right <= rc.left || rc.bottom <= rc.top;
}

}  // namespace

bool copy_utf8_to_clipboard(HWND owner, std::string_view utf8_text) noexcept {
    return platform::copy_utf8_to_clipboard(owner, utf8_text);
}

NotePaneView::~NotePaneView() noexcept {
    destroy();
}

bool NotePaneView::create(HWND parent_hwnd,
                          IDWriteFactory* dwrite_factory,
                          const FontLoader* font_loader,
                          const Theme* theme,
                          float dpi_scale,
                          std::uint16_t editor_control_id) {
    destroy();
    if (parent_hwnd == nullptr || ::IsWindow(parent_hwnd) == FALSE) {
        return false;
    }

    parent_hwnd_ = parent_hwnd;
    dwrite_factory_ = dwrite_factory;
    font_loader_ = font_loader;
    theme_ = (theme != nullptr) ? theme : &default_win98_theme();
    dpi_scale_ = sanitize_dpi(dpi_scale);

    renderer_ = MarkdownRenderer{dwrite_factory_, font_loader_, theme_};
    rebuild_gdi_resources(dpi_scale_);

    if (!editor_host_.create(parent_hwnd_, font_loader_, theme_, dpi_scale_, editor_control_id,
                             false)) {
        destroy();
        return false;
    }
    editor_host_.set_visible(false);
    editor_host_.set_edit_callback([this](core::NoteId id, std::string body) -> std::uint64_t {
        if (callbacks_.on_edit_body) {
            return callbacks_.on_edit_body(id, std::move(body));
        }
        return 0;
    });
    return true;
}

void NotePaneView::destroy() noexcept {
    clear_copy_feedback();
    editor_host_.destroy();
    parent_hwnd_ = nullptr;
    dwrite_factory_ = nullptr;
    font_loader_ = nullptr;
    note_id_ = core::kInvalidNoteId;
    edit_mode_ = false;
    invalidate_layout_cache();
    parsed_doc_ = {};
    view_layout_ = {};
    chapter_rows_.clear();
    chapters_total_height_px_ = 0;
    pressed_button_ = PaneButton::None;
    dragging_thumb_ = false;
}

void NotePaneView::set_callbacks(NotePaneCallbacks callbacks) {
    callbacks_ = std::move(callbacks);
}

void NotePaneView::set_dpi_scale(float dpi_scale) noexcept {
    dpi_scale_ = sanitize_dpi(dpi_scale);
    rebuild_gdi_resources(dpi_scale_);
    editor_host_.set_dpi_scale(dpi_scale_);
    chapters_layout_valid_ = false;
}

void NotePaneView::refresh_typography() noexcept {
    layout_valid_ = false;
    cache_full_content_height_known_ = false;
    editor_host_.refresh_font();
    if (parent_hwnd_ != nullptr && ::IsWindow(parent_hwnd_) != FALSE) {
        ::InvalidateRect(parent_hwnd_, nullptr, FALSE);
    }
}

void NotePaneView::set_watcher_warning(std::wstring warning_text) {
    if (watcher_warning_ != warning_text) {
        watcher_warning_ = std::move(warning_text);
        if (callbacks_.on_layout_changed) {
            callbacks_.on_layout_changed();
        }
    }
}

const std::wstring& NotePaneView::watcher_warning() const noexcept {
    return watcher_warning_;
}

void NotePaneView::rebuild_gdi_resources(float dpi_scale) noexcept {
    const ThemePalette& pal = theme_->palette;
    brush_chrome_.reset(::CreateSolidBrush(pal.chrome_face));
    brush_surface_.reset(::CreateSolidBrush(pal.surface));
    brush_warn_.reset(::CreateSolidBrush(pal.banner_warning_bg));
    brush_err_.reset(::CreateSolidBrush(pal.banner_error_bg));
    brush_sb_track_.reset(::CreateSolidBrush(RGB(236, 234, 228)));

    pen_hi_.reset(::CreatePen(PS_SOLID, 1, pal.highlight));
    pen_face_.reset(::CreatePen(PS_SOLID, 1, pal.chrome_face));
    pen_sh_.reset(::CreatePen(PS_SOLID, 1, pal.shadow));
    pen_dark_.reset(::CreatePen(PS_SOLID, 1, pal.dark_shadow));
    pen_warn_border_.reset(::CreatePen(PS_SOLID, 1, pal.banner_warning_border));

    const float ui_dip = theme_->typography.ui_chrome_dip;
    const FontLoader fallback_loader{};
    const FontLoader& loader = (font_loader_ != nullptr) ? *font_loader_ : fallback_loader;
    font_ui_ = loader.create_gdi_font(false, ui_dip, dpi_scale, FW_MEDIUM, false);
    font_ui_bold_ = loader.create_gdi_font(false, ui_dip, dpi_scale, FW_BOLD, false);
}

void NotePaneView::invalidate_layout_cache() noexcept {
    parsed_valid_ = false;
    layout_valid_ = false;
    cache_full_content_height_known_ = false;
    chapters_layout_valid_ = false;
}

float NotePaneView::current_body_font_dip() const noexcept {
    const float raw_theme =
        (theme_ != nullptr) ? theme_->typography.base_body_dip : kMinBaseBodyFontDip;
    const float raw_loader =
        (font_loader_ != nullptr) ? font_loader_->base_body_font_dip() : kMinBaseBodyFontDip;
    return resolve_effective_font_dip(raw_theme, raw_loader);
}

void NotePaneView::clear_copy_feedback() noexcept {
    copied_code_block_index_.reset();
    if (copy_feedback_timer_armed_) {
        if (parent_hwnd_ != nullptr && ::IsWindow(parent_hwnd_) != FALSE) {
            ::KillTimer(parent_hwnd_, kCodeCopyFeedbackTimerId);
        }
        copy_feedback_timer_armed_ = false;
    }
}

void NotePaneView::bind_note(const core::NoteStore& store, core::NoteId note_id) {
    const bool changing_note = (note_id != note_id_);
    note_id_ = note_id;

    const core::NoteRecord* rec = store.find(note_id_);
    if (changing_note || rec == nullptr) {
        clear_copy_feedback();
        if (pressed_button_ != PaneButton::None || dragging_thumb_) {
            pressed_button_ = PaneButton::None;
            dragging_thumb_ = false;
            if (parent_hwnd_ != nullptr && ::GetCapture() == parent_hwnd_) {
                ::ReleaseCapture();
            }
        }
    }
    if (rec == nullptr) {
        edit_mode_ = false;
        view_scroll_y_dip_ = 0.0f;
        chapters_scroll_y_dip_ = 0.0f;
        invalidate_layout_cache();
        parsed_doc_ = {};
        view_layout_ = {};
        chapter_rows_.clear();
        chapters_total_height_px_ = 0;
        editor_host_.clear_note();
        editor_host_.set_visible(false);
        return;
    }

    const core::NoteFormat fmt = effective_format(store);
    if (!changing_note &&
        (cache_note_id_ != rec->id || cache_content_revision_ != rec->content_revision ||
         cache_format_ != fmt)) {
        clear_copy_feedback();
    }
    if (changing_note) {
        view_scroll_y_dip_ = 0.0f;
        chapters_scroll_y_dip_ = 0.0f;
        invalidate_layout_cache();
        edit_mode_ = (rec->lock_mode == core::NoteLockMode::Unlocked) &&
                     should_default_to_edit_mode(rec->body);
    } else if (rec->lock_mode != core::NoteLockMode::Unlocked && edit_mode_) {
        edit_mode_ = false;
        invalidate_layout_cache();
    }

    editor_host_.set_monospace(fmt == core::NoteFormat::PlainText);
    (void)editor_host_.load_note(*rec);
    editor_host_.set_visible(edit_mode_);
    if (edit_mode_ && !is_empty_rect(content_px_)) {
        editor_host_.set_bounds(content_px_);
    }
}

void NotePaneView::on_note_store_event(const core::NoteStore& store, const core::NoteEvent& ev) {
    if (ev.kind == core::NoteEventKind::NoteListReordered) {
        return;
    }
    if (ev.note_id != note_id_) {
        return;
    }

    if (ev.kind == core::NoteEventKind::NoteDeleted ||
        ev.kind == core::NoteEventKind::NoteClosed) {
        bind_note(store, core::kInvalidNoteId);
        return;
    }

    const core::NoteRecord* rec = store.find(note_id_);
    if (rec == nullptr) {
        bind_note(store, core::kInvalidNoteId);
        return;
    }

    const core::NoteFormat fmt = effective_format(store);
    editor_host_.set_monospace(fmt == core::NoteFormat::PlainText);
    (void)editor_host_.sync_from_store(*rec);

    bool forced_view_mode = false;
    if (ev.kind == core::NoteEventKind::NoteMetadataChanged &&
        rec->lock_mode != core::NoteLockMode::Unlocked) {
        if (pressed_button_ == PaneButton::ToggleMode) {
            pressed_button_ = PaneButton::None;
            if (parent_hwnd_ != nullptr && ::GetCapture() == parent_hwnd_) {
                ::ReleaseCapture();
            }
        }
        if (edit_mode_) {
            edit_mode_ = false;
            editor_host_.set_visible(false);
            forced_view_mode = true;
        }
    }

    if (ev.kind == core::NoteEventKind::NoteContentChanged ||
        ev.kind == core::NoteEventKind::NoteMetadataChanged ||
        ev.kind == core::NoteEventKind::NoteReloaded) {
        const bool doc_identity_changed =
            cache_note_id_ != rec->id || cache_content_revision_ != rec->content_revision ||
            cache_format_ != fmt;
        if (ev.kind == core::NoteEventKind::NoteContentChanged ||
            ev.kind == core::NoteEventKind::NoteReloaded || doc_identity_changed) {
            clear_copy_feedback();
        }
        invalidate_layout_cache();
    }

    if (forced_view_mode && callbacks_.on_layout_changed) {
        callbacks_.on_layout_changed();
    }
}

void NotePaneView::set_edit_mode(const core::NoteStore& store, bool edit_mode) {
    const core::NoteRecord* rec = store.find(note_id_);
    if (rec == nullptr) {
        edit_mode_ = false;
        editor_host_.set_visible(false);
        return;
    }
    if (edit_mode && rec->lock_mode != core::NoteLockMode::Unlocked) {
        return;
    }
    if (edit_mode_ == edit_mode) {
        return;
    }
    edit_mode_ = edit_mode;
    if (edit_mode_) {
        clear_copy_feedback();
        const core::NoteFormat fmt = effective_format(store);
        editor_host_.set_monospace(fmt == core::NoteFormat::PlainText);
        (void)editor_host_.load_note(*rec);
        if (!is_empty_rect(content_px_)) {
            editor_host_.set_bounds(content_px_);
        }
        editor_host_.set_visible(true);
        editor_host_.focus();
    } else {
        editor_host_.set_visible(false);
        invalidate_layout_cache();
    }
    if (callbacks_.on_layout_changed) {
        callbacks_.on_layout_changed();
    }
}

void NotePaneView::toggle_edit_mode(const core::NoteStore& store) {
    set_edit_mode(store, !edit_mode_);
}

void NotePaneView::set_chapters_collapsed(bool collapsed) {
    if (chapters_collapsed_ == collapsed) {
        return;
    }
    chapters_collapsed_ = collapsed;
    if (callbacks_.on_layout_changed) {
        callbacks_.on_layout_changed();
    }
}

void NotePaneView::toggle_chapters_collapsed(const core::NoteStore& store) {
    if (effective_format(store) != core::NoteFormat::Markdown) {
        return;
    }
    set_chapters_collapsed(!chapters_collapsed_);
}

bool NotePaneView::jump_to_heading(const core::NoteStore& store, std::size_t heading_index) {
    if (effective_format(store) != core::NoteFormat::Markdown) {
        return false;
    }
    if (edit_mode_) {
        set_edit_mode(store, false);
    }
    ensure_layout_up_to_date(store);
    const auto target_y = heading_scroll_y(view_layout_, heading_index);
    if (!target_y.has_value()) {
        return false;
    }
    view_scroll_y_dip_ = *target_y;
    clamp_view_scroll();
    compute_scrollbar_geometry();
    return true;
}

void NotePaneView::scroll_view_by(float delta_dip) {
    if (!std::isfinite(delta_dip)) {
        return;
    }
    view_scroll_y_dip_ += delta_dip;
    clamp_view_scroll();
    compute_scrollbar_geometry();
}

void NotePaneView::scroll_chapters_by(float delta_dip) {
    if (!std::isfinite(delta_dip)) {
        return;
    }
    chapters_scroll_y_dip_ += delta_dip;
    clamp_chapters_scroll();
}

HDWP NotePaneView::update_layout(const core::NoteStore& store,
                                 const core::RectDip& middle_panel_dip,
                                 const core::RectDip& chapters_panel_dip,
                                 bool show_chapters_panel,
                                 float dpi_scale,
                                 HDWP hdwp,
                                 bool rebuild_view_layout) {
    dpi_scale_ = sanitize_dpi(dpi_scale);
    middle_panel_px_ = to_win_rect(middle_panel_dip, dpi_scale_);
    chapters_panel_px_ = to_win_rect(chapters_panel_dip, dpi_scale_);
    show_chapters_panel_ = show_chapters_panel && !is_empty_rect(chapters_panel_px_);

    const core::NoteRecord* rec = store.find(note_id_);
    const core::NoteFormat fmt = effective_format(store);

    // Inset middle panel by 2px sunken border.
    RECT inner = middle_panel_px_;
    ::InflateRect(&inner, -2, -2);
    if (inner.right < inner.left) {
        inner.right = inner.left;
    }
    if (inner.bottom < inner.top) {
        inner.bottom = inner.top;
    }

    int cursor_y = inner.top;
    const int header_h = dip_to_px(kHeaderHeightDip, dpi_scale_);
    header_px_ = RECT{inner.left, cursor_y, inner.right, std::min<LONG>(inner.bottom, cursor_y + header_h)};
    cursor_y = header_px_.bottom;

    // Header icon buttons (20x18 DIP):
    // - Optional far-left Left Panel toggle (MainWindow only; omitted when callback is empty).
    // - Far-right: optional .md Chapters toggle, then Edit/View toggle.
    const int btn_pad = std::max(2, dip_to_px(3.0f, dpi_scale_));
    const int header_inner_h = static_cast<int>(header_px_.bottom - header_px_.top);
    const int icon_btn_w = std::max(16, dip_to_px(20.0f, dpi_scale_));
    const int icon_btn_h = std::min(
        header_inner_h,
        std::max(14, std::min(header_inner_h - btn_pad * 2, dip_to_px(18.0f, dpi_scale_))));
    const int btn_y = header_px_.top + (header_inner_h - icon_btn_h) / 2;
    const bool has_header_height = (header_inner_h > 0 && icon_btn_h > 0);

    if (has_header_height && static_cast<bool>(callbacks_.on_toggle_left_panel) &&
        header_px_.left + btn_pad + icon_btn_w <= header_px_.right) {
        btn_left_panel_px_ = RECT{
            header_px_.left + btn_pad,
            btn_y,
            header_px_.left + btn_pad + icon_btn_w,
            btn_y + icon_btn_h,
        };
    } else {
        btn_left_panel_px_ = RECT{};
    }

    const int min_right_x = !is_empty_rect(btn_left_panel_px_)
                                ? static_cast<int>(btn_left_panel_px_.right) + btn_pad
                                : static_cast<int>(header_px_.left) + btn_pad;
    int btn_right = static_cast<int>(header_px_.right) - btn_pad;
    has_chapters_btn_ = (rec != nullptr && fmt == core::NoteFormat::Markdown);
    if (has_header_height && has_chapters_btn_ && btn_right - icon_btn_w >= min_right_x) {
        btn_chapters_px_ = RECT{btn_right - icon_btn_w, btn_y, btn_right, btn_y + icon_btn_h};
        btn_right = static_cast<int>(btn_chapters_px_.left) - btn_pad;
    } else {
        btn_chapters_px_ = RECT{};
    }

    const bool is_locked = (rec != nullptr && rec->lock_mode != core::NoteLockMode::Unlocked);
    if (has_header_height && rec != nullptr && !is_locked &&
        btn_right - icon_btn_w >= min_right_x) {
        btn_mode_px_ = RECT{btn_right - icon_btn_w, btn_y, btn_right, btn_y + icon_btn_h};
    } else {
        btn_mode_px_ = RECT{};
    }

    const int title_start_x = !is_empty_rect(btn_left_panel_px_)
                                  ? (btn_left_panel_px_.right + dip_to_px(6.0f, dpi_scale_))
                                  : (header_px_.left + dip_to_px(8.0f, dpi_scale_));
    const int right_edge_x =
        !is_empty_rect(btn_mode_px_)
            ? static_cast<int>(btn_mode_px_.left)
            : (!is_empty_rect(btn_chapters_px_) ? static_cast<int>(btn_chapters_px_.left)
                                                : static_cast<int>(header_px_.right));
    const int title_right =
        std::max<int>(title_start_x, right_edge_x - dip_to_px(6.0f, dpi_scale_));

    int title_left = title_start_x;
    if (has_header_height && is_locked) {
        const int lock_sz = std::max(10, dip_to_px(12.0f, dpi_scale_));
        if (header_inner_h >= lock_sz && title_start_x + lock_sz <= title_right) {
            const int lock_y = header_px_.top + (header_inner_h - lock_sz) / 2;
            header_lock_px_ =
                RECT{title_start_x, lock_y, title_start_x + lock_sz, lock_y + lock_sz};
            title_left = std::min(
                title_right,
                static_cast<int>(header_lock_px_.right) + dip_to_px(4.0f, dpi_scale_));
        } else {
            header_lock_px_ = RECT{};
        }
    } else {
        header_lock_px_ = RECT{};
    }
    header_title_px_ =
        has_header_height ? RECT{title_left, header_px_.top, title_right, header_px_.bottom}
                          : RECT{};

    // Optional banners directly under header.
    const int banner_h = dip_to_px(kBannerHeightDip, dpi_scale_);
    show_conflict_banner_ = (rec != nullptr && rec->sync.external_change_pending);
    show_missing_banner_ = (rec != nullptr && rec->sync.missing && !rec->sync.external_change_pending);
    show_watcher_banner_ = !watcher_warning_.empty();

    if (show_conflict_banner_) {
        conflict_banner_px_ =
            RECT{inner.left, cursor_y, inner.right, std::min<LONG>(inner.bottom, cursor_y + banner_h)};
        cursor_y = conflict_banner_px_.bottom;
        const int keep_w = dip_to_px(110.0f, dpi_scale_);
        const int reload_w = dip_to_px(116.0f, dpi_scale_);
        const int bh = std::max(14, static_cast<int>(conflict_banner_px_.bottom - conflict_banner_px_.top) - 6);
        const int by = conflict_banner_px_.top + 3;
        int rx = conflict_banner_px_.right - btn_pad;
        btn_keep_px_ = RECT{std::max<LONG>(conflict_banner_px_.left, rx - keep_w), by, rx, by + bh};
        rx = btn_keep_px_.left - btn_pad;
        btn_reload_px_ = RECT{std::max<LONG>(conflict_banner_px_.left, rx - reload_w), by, rx, by + bh};
    } else {
        conflict_banner_px_ = RECT{};
        btn_reload_px_ = RECT{};
        btn_keep_px_ = RECT{};
    }

    if (show_missing_banner_) {
        missing_banner_px_ =
            RECT{inner.left, cursor_y, inner.right, std::min<LONG>(inner.bottom, cursor_y + banner_h)};
        cursor_y = missing_banner_px_.bottom;
    } else {
        missing_banner_px_ = RECT{};
    }

    if (show_watcher_banner_) {
        watcher_banner_px_ =
            RECT{inner.left, cursor_y, inner.right, std::min<LONG>(inner.bottom, cursor_y + banner_h)};
        cursor_y = watcher_banner_px_.bottom;
    } else {
        watcher_banner_px_ = RECT{};
    }

    content_px_ = RECT{inner.left, cursor_y, inner.right, std::max<LONG>(cursor_y, inner.bottom)};

    // Chapters panel inner geometry.
    if (show_chapters_panel_) {
        RECT c_inner = chapters_panel_px_;
        ::InflateRect(&c_inner, -2, -2);
        const int ch_h = dip_to_px(kChapterHeaderHeightDip, dpi_scale_);
        chapters_header_px_ =
            RECT{c_inner.left, c_inner.top, c_inner.right, std::min<LONG>(c_inner.bottom, c_inner.top + ch_h)};
        chapters_list_px_ = RECT{c_inner.left, chapters_header_px_.bottom, c_inner.right,
                                 std::max<LONG>(chapters_header_px_.bottom, c_inner.bottom)};
    } else {
        chapters_header_px_ = RECT{};
        chapters_list_px_ = RECT{};
    }

    // Position or hide NoteEditorHost cleanly.
    const bool show_editor = (rec != nullptr && edit_mode_ && !is_empty_rect(content_px_));
    if (editor_host_.is_created()) {
        const int cw = std::max<int>(0, static_cast<int>(content_px_.right - content_px_.left));
        const int ch = std::max<int>(0, static_cast<int>(content_px_.bottom - content_px_.top));
        if (hdwp != nullptr) {
            const UINT flags = SWP_NOZORDER | SWP_NOACTIVATE |
                               (show_editor ? SWP_SHOWWINDOW : SWP_HIDEWINDOW);
            hdwp = ::DeferWindowPos(hdwp, editor_host_.hwnd(), nullptr, content_px_.left,
                                    content_px_.top, cw, ch, flags);
        } else {
            editor_host_.set_bounds(content_px_);
            editor_host_.set_visible(show_editor);
        }
    }

    // In Edit Mode with Chapters visible, parse headings only without building invisible ViewLayout.
    // Always rebuild Chapters row wrapping (even when rebuild_view_layout == false during splitter drag).
    if (rec != nullptr && !edit_mode_) {
        if (rebuild_view_layout) {
            ensure_layout_up_to_date(store);
            if (show_chapters_panel_) {
                ensure_chapters_layout_up_to_date();
                clamp_scrolls();
            } else {
                ensure_chapters_layout_up_to_date();
            }
        } else if (show_chapters_panel_) {
            ensure_parsed_up_to_date(store);
            ensure_chapters_layout_up_to_date();
            clamp_scrolls();
        } else {
            ensure_chapters_layout_up_to_date();
        }
    } else if (rec != nullptr && show_chapters_panel_) {
        ensure_parsed_up_to_date(store);
        ensure_chapters_layout_up_to_date();
        clamp_scrolls();
        view_area_px_ = content_px_;
        has_scrollbar_ = false;
    } else {
        ensure_chapters_layout_up_to_date();
        view_area_px_ = content_px_;
        has_scrollbar_ = false;
    }

    return hdwp;
}

void NotePaneView::ensure_parsed_up_to_date(const core::NoteStore& store) {
    const core::NoteRecord* rec = store.find(note_id_);
    if (rec == nullptr) {
        parsed_doc_ = {};
        parsed_valid_ = false;
        return;
    }
    const core::NoteFormat fmt = effective_format(store);
    if (parsed_valid_ && parsed_note_id_ == rec->id &&
        parsed_content_revision_ == rec->content_revision && parsed_format_ == fmt) {
        return;
    }
    parsed_doc_ = core::parse_markdown(rec->body, fmt);
    parsed_note_id_ = rec->id;
    parsed_content_revision_ = rec->content_revision;
    parsed_format_ = fmt;
    parsed_valid_ = true;
}

void NotePaneView::ensure_layout_up_to_date(const core::NoteStore& store) {
    const core::NoteRecord* rec = store.find(note_id_);
    if (rec == nullptr) {
        clear_copy_feedback();
        parsed_doc_ = {};
        view_layout_ = {};
        parsed_valid_ = false;
        layout_valid_ = false;
        cache_full_content_height_known_ = false;
        view_area_px_ = content_px_;
        has_scrollbar_ = false;
        return;
    }

    ensure_parsed_up_to_date(store);

    const core::NoteFormat fmt = effective_format(store);
    const bool doc_identity_changed = cache_note_id_ != rec->id ||
                                      cache_content_revision_ != rec->content_revision ||
                                      cache_format_ != fmt;
    if (doc_identity_changed) {
        clear_copy_feedback();
    }
    const int content_w_px = std::max<int>(0, static_cast<int>(content_px_.right - content_px_.left));
    const int content_h_px = std::max<int>(0, static_cast<int>(content_px_.bottom - content_px_.top));
    const float full_w_dip = std::max(64.0f, static_cast<float>(content_w_px) / dpi_scale_);
    const float view_h_dip = static_cast<float>(content_h_px) / dpi_scale_;
    const float live_body_font_dip = current_body_font_dip();

    const bool doc_matches = layout_valid_ && cache_note_id_ == rec->id &&
                             cache_content_revision_ == rec->content_revision &&
                             cache_format_ == fmt &&
                             std::fabs(cache_body_font_dip_ - live_body_font_dip) < 0.01f;
    const bool width_matches = doc_matches && std::fabs(cache_full_width_dip_ - full_w_dip) < 0.25f;
    const int sb_w_px = dip_to_px(kScrollbarWidthDip, dpi_scale_);
    const bool can_have_scrollbar = !edit_mode_ && view_h_dip > 1.0f &&
                                    full_w_dip > kScrollbarWidthDip + 64.0f &&
                                    content_w_px > sb_w_px + 16 && content_h_px > sb_w_px * 2 + 8;

    if (!width_matches) {
        // Speculatively build once using the prior scrollbar assumption; rebuild only if it flips.
        const bool guess_sb = can_have_scrollbar && cache_has_scrollbar_;
        float chosen_w = guess_sb ? (full_w_dip - kScrollbarWidthDip) : full_w_dip;
        view_layout_ = renderer_.build_layout(parsed_doc_, fmt, rec->body, chosen_w);

        bool actual_sb = guess_sb;
        bool full_h_known = !guess_sb;
        float full_h = !guess_sb ? view_layout_.content_height_dip : 0.0f;

        if (!guess_sb) {
            if (can_have_scrollbar && view_layout_.content_height_dip > view_h_dip + 0.5f) {
                actual_sb = true;
                chosen_w = full_w_dip - kScrollbarWidthDip;
                view_layout_ = renderer_.build_layout(parsed_doc_, fmt, rec->body, chosen_w);
            }
        } else {
            if (view_layout_.content_height_dip <= view_h_dip + 0.5f) {
                actual_sb = false;
                chosen_w = full_w_dip;
                view_layout_ = renderer_.build_layout(parsed_doc_, fmt, rec->body, chosen_w);
                full_h = view_layout_.content_height_dip;
                full_h_known = true;
            }
        }

        cache_note_id_ = rec->id;
        cache_content_revision_ = rec->content_revision;
        cache_format_ = fmt;
        cache_full_width_dip_ = full_w_dip;
        cache_full_content_height_dip_ = full_h;
        cache_full_content_height_known_ = full_h_known;
        cache_viewport_width_dip_ = chosen_w;
        cache_body_font_dip_ = live_body_font_dip;
        cache_has_scrollbar_ = actual_sb;
        layout_valid_ = true;
    } else if (!cache_has_scrollbar_) {
        const bool want_sb =
            can_have_scrollbar && (view_layout_.content_height_dip > view_h_dip + 0.5f);
        if (want_sb) {
            cache_full_content_height_dip_ = view_layout_.content_height_dip;
            cache_full_content_height_known_ = true;
            const float chosen_w = full_w_dip - kScrollbarWidthDip;
            view_layout_ = renderer_.build_layout(parsed_doc_, fmt, rec->body, chosen_w);
            cache_viewport_width_dip_ = chosen_w;
            cache_has_scrollbar_ = true;
        }
    } else {
        const bool definitely_fits =
            !can_have_scrollbar ||
            (cache_full_content_height_known_ && cache_full_content_height_dip_ <= view_h_dip + 0.5f) ||
            (view_layout_.content_height_dip <= view_h_dip + 0.5f);
        if (definitely_fits) {
            view_layout_ = renderer_.build_layout(parsed_doc_, fmt, rec->body, full_w_dip);
            cache_full_content_height_dip_ = view_layout_.content_height_dip;
            cache_full_content_height_known_ = true;
            cache_viewport_width_dip_ = full_w_dip;
            cache_has_scrollbar_ = false;
        }
    }

    clamp_view_scroll();
    compute_scrollbar_geometry();
}

void NotePaneView::compute_scrollbar_geometry() noexcept {
    const int content_w_px = std::max<int>(0, static_cast<int>(content_px_.right - content_px_.left));
    const int content_h_px = std::max<int>(0, static_cast<int>(content_px_.bottom - content_px_.top));
    const float view_h_dip = static_cast<float>(content_h_px) / dpi_scale_;
    const int sb_w_px = dip_to_px(kScrollbarWidthDip, dpi_scale_);

    has_scrollbar_ = !edit_mode_ && view_h_dip > 1.0f &&
                     view_layout_.content_height_dip > view_h_dip + 0.5f &&
                     content_w_px > sb_w_px + 16 && content_h_px > sb_w_px * 2 + 8;

    if (!has_scrollbar_) {
        view_area_px_ = content_px_;
        scrollbar_px_ = RECT{};
        sb_up_px_ = RECT{};
        sb_down_px_ = RECT{};
        sb_track_px_ = RECT{};
        sb_thumb_px_ = RECT{};
        return;
    }

    view_area_px_ = RECT{content_px_.left, content_px_.top, content_px_.right - sb_w_px,
                         content_px_.bottom};
    scrollbar_px_ = RECT{content_px_.right - sb_w_px, content_px_.top, content_px_.right,
                         content_px_.bottom};
    sb_up_px_ = RECT{scrollbar_px_.left, scrollbar_px_.top, scrollbar_px_.right,
                     scrollbar_px_.top + sb_w_px};
    sb_down_px_ = RECT{scrollbar_px_.left, scrollbar_px_.bottom - sb_w_px, scrollbar_px_.right,
                       scrollbar_px_.bottom};
    sb_track_px_ = RECT{scrollbar_px_.left, sb_up_px_.bottom, scrollbar_px_.right, sb_down_px_.top};

    const int track_h = std::max<int>(1, static_cast<int>(sb_track_px_.bottom - sb_track_px_.top));
    const float ratio = std::clamp(view_h_dip / std::max(1.0f, view_layout_.content_height_dip),
                                   0.05f, 1.0f);
    const int thumb_h = std::clamp(static_cast<int>(std::lround(static_cast<float>(track_h) * ratio)),
                                   std::min(track_h, std::max(16, sb_w_px)), track_h);
    const float max_scroll = std::max(1.0f, max_view_scroll_dip());
    const float scroll_frac = std::clamp(view_scroll_y_dip_ / max_scroll, 0.0f, 1.0f);
    const int max_thumb_travel = std::max(0, track_h - thumb_h);
    const int thumb_y =
        sb_track_px_.top + static_cast<int>(std::lround(scroll_frac * static_cast<float>(max_thumb_travel)));

    sb_thumb_px_ = RECT{sb_track_px_.left, thumb_y, sb_track_px_.right, thumb_y + thumb_h};
}

float NotePaneView::max_view_scroll_dip() const noexcept {
    const float view_h_dip =
        static_cast<float>(std::max<int>(0, static_cast<int>(content_px_.bottom - content_px_.top))) /
        dpi_scale_;
    return std::max(0.0f, view_layout_.content_height_dip - view_h_dip);
}

void NotePaneView::ensure_chapters_layout_up_to_date() {
    const int list_w_px =
        std::max<int>(0, static_cast<int>(chapters_list_px_.right - chapters_list_px_.left));
    if (!show_chapters_panel_ || !parsed_valid_) {
        chapter_rows_.clear();
        chapters_total_height_px_ = 0;
        chapters_layout_valid_ = false;
        return;
    }
    if (parsed_doc_.headings.empty() || list_w_px <= 0) {
        chapter_rows_.clear();
        chapters_total_height_px_ = 0;
        chapters_cache_note_id_ = parsed_note_id_;
        chapters_cache_revision_ = parsed_content_revision_;
        chapters_cache_format_ = parsed_format_;
        chapters_cache_width_px_ = list_w_px;
        chapters_cache_dpi_scale_ = dpi_scale_;
        chapters_layout_valid_ = true;
        return;
    }

    if (chapters_layout_valid_ && chapters_cache_note_id_ == parsed_note_id_ &&
        chapters_cache_revision_ == parsed_content_revision_ &&
        chapters_cache_format_ == parsed_format_ && chapters_cache_width_px_ == list_w_px &&
        std::fabs(chapters_cache_dpi_scale_ - dpi_scale_) < 0.001f) {
        return;
    }

    chapter_rows_.clear();
    chapter_rows_.reserve(parsed_doc_.headings.size());

    const int list_pad_y = dip_to_px(4.0f, dpi_scale_);
    const int base_indent = dip_to_px(6.0f, dpi_scale_);
    const int right_pad = dip_to_px(6.0f, dpi_scale_);
    const int row_pad_y = std::max(2, dip_to_px(3.0f, dpi_scale_));
    const int min_row_h = std::max(16, dip_to_px(kChapterMinRowHeightDip, dpi_scale_));
    const int usable_right = std::max(1, list_w_px - right_pad);
    const int min_text_w =
        std::min(std::max(1, usable_right - base_indent), dip_to_px(48.0f, dpi_scale_));
    const int max_indent = std::max(0, usable_right - min_text_w);

    platform::UniqueMemoryDc mem_dc(::CreateCompatibleDC(nullptr));
    HGDIOBJ old_font = nullptr;
    int fallback_line_h = std::max(12, dip_to_px(14.0f, dpi_scale_));
    if (mem_dc && font_ui_) {
        old_font = ::SelectObject(mem_dc.get(), font_ui_.get());
        TEXTMETRICW tm{};
        if (::GetTextMetricsW(mem_dc.get(), &tm) != FALSE && tm.tmHeight > 0) {
            fallback_line_h = static_cast<int>(tm.tmHeight);
        }
    }

    std::int64_t cursor_y = list_pad_y;
    constexpr std::int64_t kMaxInt = static_cast<std::int64_t>((std::numeric_limits<int>::max)());
    for (std::size_t i = 0; i < parsed_doc_.headings.size(); ++i) {
        const core::ChapterHeading& h = parsed_doc_.headings[i];
        const int level = std::clamp<int>(static_cast<int>(h.level), 1, 6);
        const int raw_indent =
            dip_to_px(6.0f + static_cast<float>(level - 1) * 10.0f, dpi_scale_);
        const int text_left = std::clamp(raw_indent, 0, max_indent);
        const int text_right = std::max(text_left + 1, usable_right);
        const int text_w = std::max(1, text_right - text_left);

        std::wstring wide_label;
        if (auto conv = platform::utf8_to_wide(h.plain_text); conv.has_value()) {
            wide_label = std::move(*conv);
        } else {
            wide_label = L"\uFFFD";
        }

        int measured_h = fallback_line_h;
        if (mem_dc && !wide_label.empty()) {
            RECT calc_rc{0, 0, text_w, 0};
            const int res = ::DrawTextW(
                mem_dc.get(), wide_label.c_str(), static_cast<int>(wide_label.size()), &calc_rc,
                DT_CALCRECT | DT_WORDBREAK | DT_EDITCONTROL | DT_NOPREFIX);
            if (res > 0) {
                measured_h = std::max(fallback_line_h,
                                      static_cast<int>(calc_rc.bottom - calc_rc.top));
            }
        }

        const int row_h = std::max(min_row_h, measured_h + row_pad_y * 2);
        ChapterRowLayout row{};
        row.top_px = static_cast<int>(std::min(cursor_y, kMaxInt));
        row.height_px = row_h;
        row.text_left_px = text_left;
        row.text_right_px = text_right;
        row.heading_level = level;
        row.heading_index = i;
        row.wide_label = std::move(wide_label);
        chapter_rows_.push_back(std::move(row));
        cursor_y = std::min(kMaxInt, cursor_y + static_cast<std::int64_t>(row_h));
    }

    if (mem_dc && old_font != nullptr) {
        ::SelectObject(mem_dc.get(), old_font);
    }

    chapters_total_height_px_ =
        static_cast<int>(std::min(kMaxInt, cursor_y + static_cast<std::int64_t>(list_pad_y)));
    chapters_cache_note_id_ = parsed_note_id_;
    chapters_cache_revision_ = parsed_content_revision_;
    chapters_cache_format_ = parsed_format_;
    chapters_cache_width_px_ = list_w_px;
    chapters_cache_dpi_scale_ = dpi_scale_;
    chapters_layout_valid_ = true;
}

float NotePaneView::max_chapters_scroll_dip() const noexcept {
    const int list_h_px =
        std::max<int>(0, static_cast<int>(chapters_list_px_.bottom - chapters_list_px_.top));
    const int max_scroll_px = std::max(0, chapters_total_height_px_ - list_h_px);
    return static_cast<float>(max_scroll_px) / dpi_scale_;
}

void NotePaneView::clamp_view_scroll() noexcept {
    if (!std::isfinite(view_scroll_y_dip_) || view_scroll_y_dip_ < 0.0f) {
        view_scroll_y_dip_ = 0.0f;
    } else {
        view_scroll_y_dip_ = std::min(view_scroll_y_dip_, max_view_scroll_dip());
    }
}

void NotePaneView::clamp_chapters_scroll() noexcept {
    if (!std::isfinite(chapters_scroll_y_dip_) || chapters_scroll_y_dip_ < 0.0f) {
        chapters_scroll_y_dip_ = 0.0f;
    } else {
        chapters_scroll_y_dip_ = std::min(chapters_scroll_y_dip_, max_chapters_scroll_dip());
    }
}

void NotePaneView::clamp_scrolls() noexcept {
    clamp_view_scroll();
    clamp_chapters_scroll();
}

void NotePaneView::draw_button(HDC dc,
                               const RECT& rc,
                               std::wstring_view label,
                               bool pressed) const noexcept {
    if (is_empty_rect(rc)) {
        return;
    }
    ::FillRect(dc, &rc, brush_chrome_.get());
    draw_bevel(dc, rc, pressed, pen_hi_.get(), pen_face_.get(), pen_sh_.get(), pen_dark_.get());
    RECT trc = rc;
    if (pressed) {
        ::OffsetRect(&trc, 1, 1);
    }
    ::SetBkMode(dc, TRANSPARENT);
    ::SetTextColor(dc, theme_->palette.text_primary);
    ::DrawTextW(dc, label.data(), static_cast<int>(label.size()), &trc,
                DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
}

void NotePaneView::draw_icon_button(HDC dc,
                                    const RECT& rc,
                                    ClassicIcon icon,
                                    bool sunken) const noexcept {
    if (is_empty_rect(rc)) {
        return;
    }
    ::FillRect(dc, &rc, brush_chrome_.get());
    draw_bevel(dc, rc, sunken, pen_hi_.get(), pen_face_.get(), pen_sh_.get(), pen_dark_.get());
    RECT inner{rc.left + 2, rc.top + 2, rc.right - 2, rc.bottom - 2};
    if (sunken) {
        ::OffsetRect(&inner, 1, 1);
    }
    draw_pixel_icon(dc, inner, icon, theme_->palette.text_primary, dpi_scale_,
                    theme_->palette.title_active_left);
}

void NotePaneView::paint_header(HDC dc,
                                const core::NoteRecord* rec,
                                core::NoteFormat fmt) const noexcept {
    if (is_empty_rect(header_px_)) {
        return;
    }
    ::FillRect(dc, &header_px_, brush_chrome_.get());

    // Bottom separator rule under header.
    HGDIOBJ old_pen = ::SelectObject(dc, pen_sh_.get());
    ::MoveToEx(dc, header_px_.left, header_px_.bottom - 1, nullptr);
    ::LineTo(dc, header_px_.right, header_px_.bottom - 1);
    ::SelectObject(dc, old_pen);

    if (!is_empty_rect(btn_left_panel_px_)) {
        draw_icon_button(dc, btn_left_panel_px_, ClassicIcon::LeftPanel,
                         pressed_button_ == PaneButton::ToggleLeftPanel || left_panel_visible_);
    }

    if (rec != nullptr && rec->lock_mode != core::NoteLockMode::Unlocked &&
        !is_empty_rect(header_lock_px_)) {
        const bool is_read_only = (rec->lock_mode == core::NoteLockMode::ReadOnly);
        const ClassicIcon lock_icon =
            is_read_only ? ClassicIcon::LockClosed : ClassicIcon::LockOpen;
        const COLORREF lock_ink = is_read_only ? theme_->palette.lock_read_only_ink
                                               : theme_->palette.lock_view_only_ink;
        draw_pixel_icon(dc, header_lock_px_, lock_icon, lock_ink, dpi_scale_);
    }

    HGDIOBJ old_font = ::SelectObject(dc, font_ui_bold_.get());
    ::SetBkMode(dc, TRANSPARENT);
    draw_note_display_title(dc, header_title_px_, rec, font_ui_bold_.get(), font_ui_.get(),
                            theme_->palette.text_primary, theme_->palette.text_muted,
                            L"(No Note Selected)");

    if (rec != nullptr) {
        if (!is_empty_rect(btn_mode_px_)) {
            draw_icon_button(dc, btn_mode_px_,
                             edit_mode_ ? ClassicIcon::ViewPage : ClassicIcon::EditPencil,
                             pressed_button_ == PaneButton::ToggleMode || edit_mode_);
        }
        if (has_chapters_btn_ && fmt == core::NoteFormat::Markdown) {
            draw_icon_button(dc, btn_chapters_px_, ClassicIcon::Chapters,
                             pressed_button_ == PaneButton::ToggleChapters || !chapters_collapsed_);
        }
    }
    ::SelectObject(dc, old_font);
}

void NotePaneView::paint_banners(HDC dc, const core::NoteRecord* rec) const noexcept {
    HGDIOBJ old_font = ::SelectObject(dc, font_ui_.get());
    ::SetBkMode(dc, TRANSPARENT);

    auto draw_banner_border = [&](const RECT& rc) {
        HGDIOBJ old_pen = ::SelectObject(dc, pen_warn_border_.get());
        ::MoveToEx(dc, rc.left, rc.bottom - 1, nullptr);
        ::LineTo(dc, rc.right, rc.bottom - 1);
        ::SelectObject(dc, old_pen);
    };

    if (show_conflict_banner_ && rec != nullptr && !is_empty_rect(conflict_banner_px_)) {
        ::FillRect(dc, &conflict_banner_px_, brush_warn_.get());
        draw_banner_border(conflict_banner_px_);
        ::SetTextColor(dc, theme_->palette.banner_warning_text);
        RECT text_rc = conflict_banner_px_;
        text_rc.left += dip_to_px(8.0f, dpi_scale_);
        text_rc.right = std::max<LONG>(text_rc.left, btn_reload_px_.left - dip_to_px(6.0f, dpi_scale_));
        constexpr std::wstring_view kConflictMsg =
            L"File changed on disk while you have unsaved edits.";
        ::DrawTextW(dc, kConflictMsg.data(), static_cast<int>(kConflictMsg.size()), &text_rc,
                    DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        draw_button(dc, btn_reload_px_, L"Reload from Disk",
                    pressed_button_ == PaneButton::ReloadFromDisk);
        draw_button(dc, btn_keep_px_, L"Keep Local Edits",
                    pressed_button_ == PaneButton::KeepLocalEdits);
    }

    if (show_missing_banner_ && rec != nullptr && !is_empty_rect(missing_banner_px_)) {
        ::FillRect(dc, &missing_banner_px_, brush_err_.get());
        draw_banner_border(missing_banner_px_);
        ::SetTextColor(dc, theme_->palette.banner_error_text);
        RECT text_rc = missing_banner_px_;
        text_rc.left += dip_to_px(8.0f, dpi_scale_);
        text_rc.right -= dip_to_px(8.0f, dpi_scale_);
        constexpr std::wstring_view kMissingMsg =
            L"File is missing on disk. Press Ctrl+S to recreate or Save As...";
        ::DrawTextW(dc, kMissingMsg.data(), static_cast<int>(kMissingMsg.size()), &text_rc,
                    DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    }

    if (show_watcher_banner_ && !watcher_warning_.empty() && !is_empty_rect(watcher_banner_px_)) {
        ::FillRect(dc, &watcher_banner_px_, brush_warn_.get());
        draw_banner_border(watcher_banner_px_);
        ::SetTextColor(dc, theme_->palette.banner_warning_text);
        RECT text_rc = watcher_banner_px_;
        text_rc.left += dip_to_px(8.0f, dpi_scale_);
        text_rc.right -= dip_to_px(8.0f, dpi_scale_);
        ::DrawTextW(dc, watcher_warning_.c_str(), static_cast<int>(watcher_warning_.size()), &text_rc,
                    DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    }

    ::SelectObject(dc, old_font);
}

void NotePaneView::paint_scrollbar(HDC dc) const noexcept {
    if (!has_scrollbar_) {
        return;
    }
    ::FillRect(dc, &sb_track_px_, brush_sb_track_.get());
    HGDIOBJ old_font = ::SelectObject(dc, font_ui_.get());
    draw_button(dc, sb_up_px_, L"\u25B2", pressed_button_ == PaneButton::ScrollUp);
    draw_button(dc, sb_down_px_, L"\u25BC", pressed_button_ == PaneButton::ScrollDown);
    if (!is_empty_rect(sb_thumb_px_)) {
        ::FillRect(dc, &sb_thumb_px_, brush_chrome_.get());
        draw_bevel(dc, sb_thumb_px_, false, pen_hi_.get(), pen_face_.get(), pen_sh_.get(),
                   pen_dark_.get());
    }
    ::SelectObject(dc, old_font);
}

void NotePaneView::paint_chapters(HDC dc) const noexcept {
    if (!show_chapters_panel_ || is_empty_rect(chapters_panel_px_)) {
        return;
    }
    ::FillRect(dc, &chapters_panel_px_, brush_chrome_.get());
    draw_bevel(dc, chapters_panel_px_, true, pen_hi_.get(), pen_face_.get(), pen_sh_.get(),
               pen_dark_.get());

    HGDIOBJ old_font = ::SelectObject(dc, font_ui_bold_.get());
    ::SetBkMode(dc, TRANSPARENT);
    ::SetTextColor(dc, theme_->palette.text_primary);

    if (!is_empty_rect(chapters_header_px_)) {
        RECT hrc = chapters_header_px_;
        hrc.left += dip_to_px(8.0f, dpi_scale_);
        ::DrawTextW(dc, L"Chapters", 8, &hrc,
                    DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        HGDIOBJ old_pen = ::SelectObject(dc, pen_sh_.get());
        ::MoveToEx(dc, chapters_header_px_.left, chapters_header_px_.bottom - 1, nullptr);
        ::LineTo(dc, chapters_header_px_.right, chapters_header_px_.bottom - 1);
        ::SelectObject(dc, old_pen);
    }

    if (!is_empty_rect(chapters_list_px_)) {
        ::FillRect(dc, &chapters_list_px_, brush_surface_.get());
        const int saved = ::SaveDC(dc);
        ::IntersectClipRect(dc, chapters_list_px_.left, chapters_list_px_.top,
                            chapters_list_px_.right, chapters_list_px_.bottom);

        ::SelectObject(dc, font_ui_.get());
        if (chapter_rows_.empty()) {
            ::SetTextColor(dc, theme_->palette.text_muted);
            RECT empty_rc = chapters_list_px_;
            ::InflateRect(&empty_rc, -dip_to_px(8.0f, dpi_scale_), -dip_to_px(8.0f, dpi_scale_));
            ::DrawTextW(dc, L"(No headings)", 13, &empty_rc,
                        DT_LEFT | DT_TOP | DT_SINGLELINE | DT_NOPREFIX);
        } else {
            const int scroll_px = dip_to_px(chapters_scroll_y_dip_, dpi_scale_);
            const int row_pad_y = std::max(2, dip_to_px(3.0f, dpi_scale_));
            const int list_h_px = static_cast<int>(chapters_list_px_.bottom - chapters_list_px_.top);
            ::SetTextColor(dc, theme_->palette.text_primary);

            const auto first_vis = std::lower_bound(
                chapter_rows_.begin(), chapter_rows_.end(), scroll_px,
                [](const ChapterRowLayout& row, int s_px) noexcept {
                    return (row.top_px + row.height_px) <= s_px;
                });

            for (auto it = first_vis; it != chapter_rows_.end(); ++it) {
                const ChapterRowLayout& row = *it;
                const int rel_top = row.top_px - scroll_px;
                if (rel_top >= list_h_px) {
                    break;
                }
                const int ry = chapters_list_px_.top + rel_top;
                RECT item_rc{
                    chapters_list_px_.left + row.text_left_px,
                    ry + row_pad_y,
                    chapters_list_px_.left + row.text_right_px,
                    ry + row.height_px - row_pad_y,
                };
                if (item_rc.right <= item_rc.left || item_rc.bottom <= item_rc.top ||
                    row.wide_label.empty()) {
                    continue;
                }
                ::DrawTextW(dc, row.wide_label.c_str(), static_cast<int>(row.wide_label.size()),
                            &item_rc, DT_LEFT | DT_TOP | DT_WORDBREAK | DT_EDITCONTROL | DT_NOPREFIX);
            }
        }
        ::RestoreDC(dc, saved);
    }

    ::SelectObject(dc, old_font);
}

HRESULT NotePaneView::paint(HDC back_dc, ID2D1DCRenderTarget* dc_rt, const core::NoteStore& store) {
    HRESULT d2d_hr = S_OK;
    if (back_dc == nullptr) {
        return E_INVALIDARG;
    }

    const core::NoteRecord* rec = store.find(note_id_);
    const core::NoteFormat fmt = effective_format(store);

    if (!is_empty_rect(middle_panel_px_)) {
        ::FillRect(back_dc, &middle_panel_px_, brush_surface_.get());
        paint_header(back_dc, rec, fmt);
        paint_banners(back_dc, rec);

        if (!edit_mode_ && !is_empty_rect(content_px_)) {
            ensure_layout_up_to_date(store);
            if (rec != nullptr && dc_rt != nullptr && !is_empty_rect(view_area_px_)) {
                d2d_hr = dc_rt->BindDC(back_dc, &view_area_px_);
                if (SUCCEEDED(d2d_hr)) {
                    dc_rt->SetDpi(dpi_scale_ * 96.0f, dpi_scale_ * 96.0f);
                    dc_rt->BeginDraw();
                    const float vw_dip =
                        static_cast<float>(view_area_px_.right - view_area_px_.left) / dpi_scale_;
                    const float vh_dip =
                        static_cast<float>(view_area_px_.bottom - view_area_px_.top) / dpi_scale_;
                    renderer_.render(dc_rt, view_layout_, core::RectDip{0.0f, 0.0f, vw_dip, vh_dip},
                                     view_scroll_y_dip_, copied_code_block_index_);
                    d2d_hr = dc_rt->EndDraw();
                }
            }
            paint_scrollbar(back_dc);
        }

        draw_bevel(back_dc, middle_panel_px_, true, pen_hi_.get(), pen_face_.get(), pen_sh_.get(),
                   pen_dark_.get());
    }

    if (show_chapters_panel_) {
        if (rec != nullptr) {
            ensure_parsed_up_to_date(store);
        }
        ensure_chapters_layout_up_to_date();
        clamp_scrolls();
        paint_chapters(back_dc);
    }

    return d2d_hr;
}

bool NotePaneView::handle_command(WPARAM wparam, LPARAM lparam) {
    return editor_host_.handle_command(wparam, lparam);
}

bool NotePaneView::handle_timer(UINT_PTR timer_id) noexcept {
    if (timer_id != kCodeCopyFeedbackTimerId) {
        return false;
    }
    const bool had_feedback = copied_code_block_index_.has_value() || copy_feedback_timer_armed_;
    clear_copy_feedback();
    return had_feedback;
}

NotePaneView::PaneButton NotePaneView::hit_pane_button(int x_px, int y_px) const noexcept {
    if (!is_empty_rect(btn_left_panel_px_) && pt_in_rect(btn_left_panel_px_, x_px, y_px)) {
        return PaneButton::ToggleLeftPanel;
    }
    if (pt_in_rect(btn_mode_px_, x_px, y_px)) {
        return PaneButton::ToggleMode;
    }
    if (has_chapters_btn_ && pt_in_rect(btn_chapters_px_, x_px, y_px)) {
        return PaneButton::ToggleChapters;
    }
    if (show_conflict_banner_) {
        if (pt_in_rect(btn_reload_px_, x_px, y_px)) {
            return PaneButton::ReloadFromDisk;
        }
        if (pt_in_rect(btn_keep_px_, x_px, y_px)) {
            return PaneButton::KeepLocalEdits;
        }
    }
    if (has_scrollbar_) {
        if (pt_in_rect(sb_up_px_, x_px, y_px)) {
            return PaneButton::ScrollUp;
        }
        if (pt_in_rect(sb_down_px_, x_px, y_px)) {
            return PaneButton::ScrollDown;
        }
    }
    return PaneButton::None;
}

int NotePaneView::hit_chapter_index(int x_px, int y_px) const noexcept {
    if (!show_chapters_panel_ || !chapters_layout_valid_ ||
        !pt_in_rect(chapters_list_px_, x_px, y_px) || chapter_rows_.empty()) {
        return -1;
    }
    const int scroll_px = dip_to_px(chapters_scroll_y_dip_, dpi_scale_);
    const int doc_y = (y_px - static_cast<int>(chapters_list_px_.top)) + scroll_px;
    if (doc_y < 0) {
        return -1;
    }
    const auto it = std::upper_bound(
        chapter_rows_.begin(), chapter_rows_.end(), doc_y,
        [](int y, const ChapterRowLayout& row) noexcept { return y < row.top_px; });
    if (it == chapter_rows_.begin()) {
        return -1;
    }
    const ChapterRowLayout& candidate = *std::prev(it);
    if (doc_y >= candidate.top_px && doc_y < candidate.top_px + candidate.height_px) {
        return static_cast<int>(candidate.heading_index);
    }
    return -1;
}

bool NotePaneView::handle_lbutton_down(const core::NoteStore& store, int x_px, int y_px) {
    const PaneButton btn = hit_pane_button(x_px, y_px);
    if (btn != PaneButton::None) {
        pressed_button_ = btn;
        if (parent_hwnd_ != nullptr) {
            ::SetCapture(parent_hwnd_);
        }
        return true;
    }

    if (has_scrollbar_ && pt_in_rect(sb_track_px_, x_px, y_px)) {
        if (pt_in_rect(sb_thumb_px_, x_px, y_px)) {
            dragging_thumb_ = true;
            drag_start_y_px_ = y_px;
            drag_start_scroll_dip_ = view_scroll_y_dip_;
            if (parent_hwnd_ != nullptr) {
                ::SetCapture(parent_hwnd_);
            }
            return true;
        }
        const float page_dip = std::max(
            48.0f, static_cast<float>(view_area_px_.bottom - view_area_px_.top) / dpi_scale_ * 0.85f);
        scroll_view_by((y_px < sb_thumb_px_.top) ? -page_dip : page_dip);
        return true;
    }

    // Chapters Panel heading jump.
    if (show_chapters_panel_ && pt_in_rect(chapters_list_px_, x_px, y_px)) {
        if (!chapters_layout_valid_) {
            ensure_parsed_up_to_date(store);
            ensure_chapters_layout_up_to_date();
            clamp_scrolls();
        }
        const int chapter_idx = hit_chapter_index(x_px, y_px);
        if (chapter_idx >= 0) {
            (void)jump_to_heading(store, static_cast<std::size_t>(chapter_idx));
            return true;
        }
    }

    // View Mode code copy / checkbox / hyperlink clicks.
    if (!edit_mode_ && layout_valid_ && pt_in_rect(view_area_px_, x_px, y_px)) {
        const core::NoteRecord* rec = store.find(note_id_);
        if (rec == nullptr) {
            return false;
        }
        ensure_layout_up_to_date(store);
        const float local_x_dip = static_cast<float>(x_px - view_area_px_.left) / dpi_scale_;
        const float local_y_dip = static_cast<float>(y_px - view_area_px_.top) / dpi_scale_;

        // Code block "Copy" works in all lock modes (including ViewOnly and ReadOnly).
        if (auto block_idx =
                hit_test_code_copy(view_layout_, local_x_dip, local_y_dip, view_scroll_y_dip_);
            block_idx.has_value() && *block_idx < parsed_doc_.blocks.size() &&
            parsed_doc_.blocks[*block_idx].kind == core::BlockKind::CodeBlock) {
            const std::string_view code_text(parsed_doc_.blocks[*block_idx].code_text);
            const bool copied = callbacks_.on_copy_code
                                    ? callbacks_.on_copy_code(code_text)
                                    : copy_utf8_to_clipboard(parent_hwnd_, code_text);
            if (copied) {
                copied_code_block_index_ = *block_idx;
                if (parent_hwnd_ != nullptr && ::IsWindow(parent_hwnd_) != FALSE) {
                    if (::SetTimer(parent_hwnd_, kCodeCopyFeedbackTimerId, kCodeCopyFeedbackMs,
                                   nullptr) != 0) {
                        copy_feedback_timer_armed_ = true;
                    }
                }
            }
            return true;
        }

        if (rec->lock_mode != core::NoteLockMode::ReadOnly) {
            if (auto mark_off =
                    hit_test_checkbox(view_layout_, local_x_dip, local_y_dip, view_scroll_y_dip_);
                mark_off.has_value()) {
                if (callbacks_.on_toggle_checkbox) {
                    callbacks_.on_toggle_checkbox(rec->id, rec->content_revision, *mark_off);
                }
                return true;
            }
        }

        if (auto href = hit_test_link(view_layout_, local_x_dip, local_y_dip, view_scroll_y_dip_);
            href.has_value()) {
            if (callbacks_.on_open_hyperlink) {
                callbacks_.on_open_hyperlink(*href);
            }
            return true;
        }
    }

    return false;
}

bool NotePaneView::handle_mouse_move(const core::NoteStore& /*store*/, int /*x_px*/, int y_px) {
    if (!dragging_thumb_ || !has_scrollbar_) {
        return false;
    }
    const int track_h = static_cast<int>(sb_track_px_.bottom - sb_track_px_.top);
    const int thumb_h = static_cast<int>(sb_thumb_px_.bottom - sb_thumb_px_.top);
    const int travel = std::max(1, track_h - thumb_h);
    const float max_scroll = max_view_scroll_dip();
    const float delta_frac = static_cast<float>(y_px - drag_start_y_px_) / static_cast<float>(travel);
    view_scroll_y_dip_ = drag_start_scroll_dip_ + delta_frac * max_scroll;
    clamp_scrolls();
    compute_scrollbar_geometry();
    return true;
}

bool NotePaneView::handle_lbutton_up(const core::NoteStore& store, int x_px, int y_px) {
    if (dragging_thumb_) {
        dragging_thumb_ = false;
        if (::GetCapture() == parent_hwnd_) {
            ::ReleaseCapture();
        }
        return true;
    }

    if (pressed_button_ == PaneButton::None) {
        return false;
    }

    const PaneButton active = pressed_button_;
    pressed_button_ = PaneButton::None;
    if (::GetCapture() == parent_hwnd_) {
        ::ReleaseCapture();
    }

    if (hit_pane_button(x_px, y_px) != active) {
        return true;
    }

    switch (active) {
        case PaneButton::ToggleLeftPanel:
            if (callbacks_.on_toggle_left_panel) {
                callbacks_.on_toggle_left_panel();
            }
            break;
        case PaneButton::ToggleMode:
            toggle_edit_mode(store);
            break;
        case PaneButton::ToggleChapters:
            toggle_chapters_collapsed(store);
            break;
        case PaneButton::ReloadFromDisk:
            if (callbacks_.on_reload_from_disk && note_id_ != core::kInvalidNoteId) {
                callbacks_.on_reload_from_disk(note_id_);
            }
            break;
        case PaneButton::KeepLocalEdits:
            if (callbacks_.on_keep_local_edits && note_id_ != core::kInvalidNoteId) {
                callbacks_.on_keep_local_edits(note_id_);
            }
            break;
        case PaneButton::ScrollUp:
            scroll_view_by(-kWheelScrollStepDip);
            break;
        case PaneButton::ScrollDown:
            scroll_view_by(kWheelScrollStepDip);
            break;
        case PaneButton::None:
            break;
    }
    return true;
}

void NotePaneView::handle_capture_changed() noexcept {
    pressed_button_ = PaneButton::None;
    dragging_thumb_ = false;
}

bool NotePaneView::handle_mouse_wheel(const core::NoteStore& store,
                                      int x_px,
                                      int y_px,
                                      int wheel_delta) {
    if (wheel_delta == 0) {
        return false;
    }
    const float notches = static_cast<float>(wheel_delta) / static_cast<float>(WHEEL_DELTA);
    const float delta_dip = -notches * kWheelScrollStepDip;

    if (show_chapters_panel_ && pt_in_rect(chapters_panel_px_, x_px, y_px)) {
        if (!chapters_layout_valid_) {
            ensure_parsed_up_to_date(store);
            ensure_chapters_layout_up_to_date();
            clamp_scrolls();
        }
        scroll_chapters_by(delta_dip);
        return true;
    }
    if (!edit_mode_ && pt_in_rect(content_px_, x_px, y_px)) {
        scroll_view_by(delta_dip);
        return true;
    }
    return false;
}

bool NotePaneView::wants_hand_cursor(const core::NoteStore& store,
                                     int x_px,
                                     int y_px) const noexcept {
    if (hit_chapter_index(x_px, y_px) >= 0) {
        return true;
    }
    if (!edit_mode_ && layout_valid_ && pt_in_rect(view_area_px_, x_px, y_px)) {
        const core::NoteRecord* rec = store.find(note_id_);
        const bool checkboxes_active =
            (rec != nullptr && rec->lock_mode != core::NoteLockMode::ReadOnly);
        const float local_x_dip = static_cast<float>(x_px - view_area_px_.left) / dpi_scale_;
        const float local_y_dip = static_cast<float>(y_px - view_area_px_.top) / dpi_scale_;
        if (hit_test_code_copy(view_layout_, local_x_dip, local_y_dip, view_scroll_y_dip_)
                .has_value() ||
            (checkboxes_active &&
             hit_test_checkbox(view_layout_, local_x_dip, local_y_dip, view_scroll_y_dip_)
                 .has_value()) ||
            hit_test_link(view_layout_, local_x_dip, local_y_dip, view_scroll_y_dip_).has_value()) {
            return true;
        }
    }
    return false;
}

std::optional<NotePaneTooltipHit> NotePaneView::hit_test_tooltip(const core::NoteStore& store,
                                                                 int x_px,
                                                                 int y_px) const {
    if (!pt_in_rect(header_px_, x_px, y_px)) {
        if (!edit_mode_ && layout_valid_ && pt_in_rect(view_area_px_, x_px, y_px)) {
            const float local_x_dip = static_cast<float>(x_px - view_area_px_.left) / dpi_scale_;
            const float local_y_dip = static_cast<float>(y_px - view_area_px_.top) / dpi_scale_;
            if (std::isfinite(local_x_dip) && std::isfinite(local_y_dip) &&
                std::isfinite(view_scroll_y_dip_)) {
                const float doc_y = local_y_dip + view_scroll_y_dip_;
                if (std::isfinite(doc_y)) {
                    for (const CodeCopyHitTarget& target : view_layout_.code_copy_targets) {
                        if (!target.rect.empty() && local_x_dip >= target.rect.x &&
                            local_x_dip < (target.rect.x + target.rect.width) &&
                            doc_y >= target.rect.y &&
                            doc_y < (target.rect.y + target.rect.height)) {
                            const core::RectDip vp_rect{
                                target.rect.x,
                                target.rect.y - view_scroll_y_dip_,
                                target.rect.width,
                                target.rect.height,
                            };
                            RECT anchor = to_win_rect(vp_rect, dpi_scale_);
                            ::OffsetRect(&anchor, view_area_px_.left, view_area_px_.top);
                            RECT clipped{};
                            if (::IntersectRect(&clipped, &anchor, &view_area_px_) == FALSE ||
                                is_empty_rect(clipped)) {
                                return std::nullopt;
                            }
                            const int zone_id = 200 + static_cast<int>(target.block_index % 700u);
                            return NotePaneTooltipHit{zone_id, clipped, L"Copy code"};
                        }
                    }
                }
            }
        }
        return std::nullopt;
    }
    if (!is_empty_rect(btn_left_panel_px_) && pt_in_rect(btn_left_panel_px_, x_px, y_px)) {
        return NotePaneTooltipHit{100, btn_left_panel_px_, L"Toggle Left Panel (Ctrl+B)"};
    }
    const bool on_lock = !is_empty_rect(header_lock_px_) && pt_in_rect(header_lock_px_, x_px, y_px);
    const bool on_mode = !is_empty_rect(btn_mode_px_) && pt_in_rect(btn_mode_px_, x_px, y_px);
    const bool on_chapters = has_chapters_btn_ && pt_in_rect(btn_chapters_px_, x_px, y_px);
    const bool on_title = pt_in_rect(header_title_px_, x_px, y_px);
    if (!on_lock && !on_mode && !on_chapters && !on_title) {
        return std::nullopt;
    }

    const core::NoteRecord* rec = store.find(note_id_);
    if (rec == nullptr) {
        return std::nullopt;
    }
    if (on_lock) {
        if (rec->lock_mode == core::NoteLockMode::ViewOnly) {
            return NotePaneTooltipHit{
                104, header_lock_px_,
                L"Locked to View Mode (editing disabled; checkboxes active)"};
        }
        if (rec->lock_mode == core::NoteLockMode::ReadOnly) {
            return NotePaneTooltipHit{
                105, header_lock_px_,
                L"Locked to Read-Only (editing & checkboxes disabled)"};
        }
    }
    if (on_mode) {
        return NotePaneTooltipHit{
            101,
            btn_mode_px_,
            edit_mode_ ? L"View Mode (Ctrl+E)" : L"Edit Mode (Ctrl+E)",
        };
    }
    if (on_chapters) {
        return NotePaneTooltipHit{102, btn_chapters_px_, L"Toggle Chapters Panel (Ctrl+\\)"};
    }
    if (on_title && rec->kind == core::NoteKind::Opened && !rec->display_path.empty()) {
        if (auto wide_path = platform::utf8_to_wide(rec->display_path);
            wide_path.has_value() && !wide_path->empty()) {
            return NotePaneTooltipHit{103, header_title_px_, std::move(*wide_path)};
        }
    }
    return std::nullopt;
}

core::NoteId NotePaneView::note_id() const noexcept { return note_id_; }
bool NotePaneView::is_edit_mode() const noexcept { return edit_mode_; }
bool NotePaneView::chapters_collapsed() const noexcept { return chapters_collapsed_; }

core::NoteFormat NotePaneView::effective_format(const core::NoteStore& store) const noexcept {
    return store.effective_format(note_id_).value_or(core::NoteFormat::Markdown);
}

bool NotePaneView::shows_chapters_panel(const core::NoteStore& store) const noexcept {
    return show_chapters_panel_ && store.find(note_id_) != nullptr &&
           effective_format(store) == core::NoteFormat::Markdown && !chapters_collapsed_;
}

float NotePaneView::view_scroll_y_dip() const noexcept { return view_scroll_y_dip_; }
float NotePaneView::chapters_scroll_y_dip() const noexcept { return chapters_scroll_y_dip_; }
const NoteEditorHost& NotePaneView::editor_host() const noexcept { return editor_host_; }
NoteEditorHost& NotePaneView::editor_host() noexcept { return editor_host_; }
const core::ParsedDocument& NotePaneView::parsed_document() const noexcept { return parsed_doc_; }
const ViewLayout& NotePaneView::view_layout() const noexcept { return view_layout_; }

}  // namespace pin_notes::ui
