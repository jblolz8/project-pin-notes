#pragma once

#include "core/LayoutModel.hpp"
#include "core/MarkdownParser.hpp"
#include "core/NoteStore.hpp"
#include "core/NoteTypes.hpp"
#include "platform/Win32Handles.hpp"
#include "ui/FontLoader.hpp"
#include "ui/MarkdownRenderer.hpp"
#include "ui/NoteEditorHost.hpp"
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
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pin_notes::ui {

// Copies UTF-8 text to the Windows clipboard as CF_UNICODETEXT (translating lone LF to CRLF)
// using RAII OpenClipboard/GlobalAlloc guards.
bool copy_utf8_to_clipboard(HWND owner, std::string_view utf8_text) noexcept;

// Flat callback table emitted by NotePaneView so the shared pane performs zero direct disk I/O.
struct NotePaneCallbacks {
    std::function<std::uint64_t(core::NoteId, std::string)> on_edit_body;
    std::function<void(core::NoteId, std::uint64_t expected_rev, std::size_t mark_offset)>
        on_toggle_checkbox;
    std::function<void(core::NoteId)> on_reload_from_disk;
    std::function<void(core::NoteId)> on_keep_local_edits;
    std::function<void(std::string_view href)> on_open_hyperlink;
    std::function<void()> on_layout_changed;
    std::function<void()> on_toggle_left_panel;
    std::function<bool(std::string_view utf8_text)> on_copy_code;
};

struct NotePaneTooltipHit {
    int zone_id = -1;
    RECT anchor_client_rc{};
    std::wstring text;
};

struct ChapterRowLayout {
    int top_px = 0;
    int height_px = 0;
    int text_left_px = 0;
    int text_right_px = 0;
    int heading_level = 1;
    std::size_t heading_index = 0;
    std::wstring wide_label;
};

// Shared flat, non-virtual note viewing/editing pane embedded in both MainWindow and PopOutWindow.
// Owns window-local UI state (edit_mode, chapters_collapsed, scroll offsets, cached ParsedDocument
// and ViewLayout, MarkdownRenderer, NoteEditorHost) and queries core::NoteStore fresh by NoteId.
class NotePaneView {
public:
    static constexpr UINT_PTR kCodeCopyFeedbackTimerId = 4;

    NotePaneView() noexcept = default;
    ~NotePaneView() noexcept;

    NotePaneView(const NotePaneView&) = delete;
    NotePaneView& operator=(const NotePaneView&) = delete;
    NotePaneView(NotePaneView&&) = delete;
    NotePaneView& operator=(NotePaneView&&) = delete;

    bool create(HWND parent_hwnd,
                IDWriteFactory* dwrite_factory,
                const FontLoader* font_loader,
                const Theme* theme = &default_win98_theme(),
                float dpi_scale = 1.0f,
                std::uint16_t editor_control_id = kDefaultEditorControlId);

    void destroy() noexcept;

    void set_callbacks(NotePaneCallbacks callbacks);
    void set_dpi_scale(float dpi_scale) noexcept;
    void refresh_typography() noexcept;
    void set_watcher_warning(std::wstring warning_text);
    const std::wstring& watcher_warning() const noexcept;
    void set_left_panel_visible(bool visible) noexcept { left_panel_visible_ = visible; }
    bool left_panel_visible() const noexcept { return left_panel_visible_; }

    // Binds a NoteId (applies empty-note auto-Edit on newly bound notes) and syncs NoteEditorHost.
    void bind_note(const core::NoteStore& store, core::NoteId note_id);
    // Synchronizes external/peer NoteStore mutations for the currently bound note.
    void on_note_store_event(const core::NoteStore& store, const core::NoteEvent& ev);

    void set_edit_mode(const core::NoteStore& store, bool edit_mode);
    void toggle_edit_mode(const core::NoteStore& store);
    void set_chapters_collapsed(bool collapsed);
    void toggle_chapters_collapsed(const core::NoteStore& store);

    bool jump_to_heading(const core::NoteStore& store, std::size_t heading_index);
    void scroll_view_by(float delta_dip);
    void scroll_chapters_by(float delta_dip);

    // Computes internal panel geometry and positions NoteEditorHost (via DeferWindowPos if hdwp != null).
    // When `rebuild_view_layout` is false (e.g., mid-drag splitter mouse moves), defers DirectWrite
    // `view_layout_` rebuild until the next paint or layout flush.
    HDWP update_layout(const core::NoteStore& store,
                       const core::RectDip& middle_panel_dip,
                       const core::RectDip& chapters_panel_dip,
                       bool show_chapters_panel,
                       float dpi_scale,
                       HDWP hdwp = nullptr,
                       bool rebuild_view_layout = true);

    // Synchronizes RICHEDIT50W EM_SETRECT margins after an EndDeferWindowPos resize.
    void refresh_editor_margins() noexcept { editor_host_.refresh_formatting_rect(); }

    // Commits a DeferWindowPos batch (when non-null) and synchronizes RICHEDIT50W EM_SETRECT margins.
    void commit_deferred_layout(HDWP hdwp) noexcept {
        if (hdwp != nullptr) {
            ::EndDeferWindowPos(hdwp);
        }
        refresh_editor_margins();
    }

    // Renders Middle Panel chrome, banners, View Mode D2D content + scrollbar, and Chapters Panel
    // into parent's 32bpp DIB back_dc_. Returns D2D EndDraw HRESULT (e.g. D2DERR_RECREATE_TARGET).
    HRESULT paint(HDC back_dc, ID2D1DCRenderTarget* dc_rt, const core::NoteStore& store);

    // Win32 input/command/timer handlers (coordinates are parent client physical pixels).
    bool handle_command(WPARAM wparam, LPARAM lparam);
    bool handle_timer(UINT_PTR timer_id) noexcept;
    bool handle_lbutton_down(const core::NoteStore& store, int x_px, int y_px);
    bool handle_mouse_move(const core::NoteStore& store, int x_px, int y_px);
    bool handle_lbutton_up(const core::NoteStore& store, int x_px, int y_px);
    void handle_capture_changed() noexcept;
    bool handle_mouse_wheel(const core::NoteStore& store, int x_px, int y_px, int wheel_delta);
    bool wants_hand_cursor(const core::NoteStore& store, int x_px, int y_px) const noexcept;
    std::optional<NotePaneTooltipHit> hit_test_tooltip(const core::NoteStore& store,
                                                       int x_px,
                                                       int y_px) const;

    core::NoteId note_id() const noexcept;
    bool is_edit_mode() const noexcept;
    bool chapters_collapsed() const noexcept;
    core::NoteFormat effective_format(const core::NoteStore& store) const noexcept;
    bool shows_chapters_panel(const core::NoteStore& store) const noexcept;
    float view_scroll_y_dip() const noexcept;
    float chapters_scroll_y_dip() const noexcept;
    const NoteEditorHost& editor_host() const noexcept;
    NoteEditorHost& editor_host() noexcept;
    const core::ParsedDocument& parsed_document() const noexcept;
    const ViewLayout& view_layout() const noexcept;
    const std::vector<ChapterRowLayout>& chapter_row_layouts() const noexcept {
        return chapter_rows_;
    }
    int chapters_total_height_px() const noexcept { return chapters_total_height_px_; }
    std::optional<std::size_t> copied_code_block_index() const noexcept {
        return copied_code_block_index_;
    }

    const RECT& reload_button_rect_px() const noexcept { return btn_reload_px_; }
    const RECT& keep_button_rect_px() const noexcept { return btn_keep_px_; }
    const RECT& left_panel_button_rect_px() const noexcept { return btn_left_panel_px_; }
    const RECT& mode_button_rect_px() const noexcept { return btn_mode_px_; }
    const RECT& chapters_button_rect_px() const noexcept { return btn_chapters_px_; }
    const RECT& lock_badge_rect_px() const noexcept { return header_lock_px_; }

private:
    enum class PaneButton {
        None,
        ToggleLeftPanel,
        ToggleMode,
        ToggleChapters,
        ReloadFromDisk,
        KeepLocalEdits,
        ScrollUp,
        ScrollDown,
    };

    void rebuild_gdi_resources(float dpi_scale) noexcept;
    void invalidate_layout_cache() noexcept;
    void clear_copy_feedback() noexcept;
    float current_body_font_dip() const noexcept;
    void ensure_parsed_up_to_date(const core::NoteStore& store);
    void ensure_layout_up_to_date(const core::NoteStore& store);
    void ensure_chapters_layout_up_to_date();
    void compute_scrollbar_geometry() noexcept;
    float max_view_scroll_dip() const noexcept;
    float max_chapters_scroll_dip() const noexcept;
    void clamp_view_scroll() noexcept;
    void clamp_chapters_scroll() noexcept;
    void clamp_scrolls() noexcept;
    PaneButton hit_pane_button(int x_px, int y_px) const noexcept;
    int hit_chapter_index(int x_px, int y_px) const noexcept;
    void paint_header(HDC dc, const core::NoteRecord* rec, core::NoteFormat fmt) const noexcept;
    void paint_banners(HDC dc, const core::NoteRecord* rec) const noexcept;
    void paint_scrollbar(HDC dc) const noexcept;
    void paint_chapters(HDC dc) const noexcept;
    void draw_button(HDC dc, const RECT& rc, std::wstring_view label, bool pressed) const noexcept;
    void draw_icon_button(HDC dc, const RECT& rc, ClassicIcon icon, bool sunken) const noexcept;

    HWND parent_hwnd_ = nullptr;
    IDWriteFactory* dwrite_factory_ = nullptr;
    const FontLoader* font_loader_ = nullptr;
    const Theme* theme_ = &default_win98_theme();
    float dpi_scale_ = 1.0f;

    core::NoteId note_id_ = core::kInvalidNoteId;
    bool edit_mode_ = false;
    bool chapters_collapsed_ = false;
    bool left_panel_visible_ = true;
    float view_scroll_y_dip_ = 0.0f;
    float chapters_scroll_y_dip_ = 0.0f;
    std::wstring watcher_warning_;

    core::ParsedDocument parsed_doc_{};
    ViewLayout view_layout_{};
    core::NoteId parsed_note_id_ = core::kInvalidNoteId;
    std::uint64_t parsed_content_revision_ = 0;
    core::NoteFormat parsed_format_ = core::NoteFormat::Markdown;
    bool parsed_valid_ = false;
    core::NoteId cache_note_id_ = core::kInvalidNoteId;
    std::uint64_t cache_content_revision_ = 0;
    core::NoteFormat cache_format_ = core::NoteFormat::Markdown;
    float cache_full_width_dip_ = -1.0f;
    float cache_full_content_height_dip_ = 0.0f;
    bool cache_full_content_height_known_ = false;
    float cache_viewport_width_dip_ = -1.0f;
    float cache_body_font_dip_ = -1.0f;
    bool cache_has_scrollbar_ = false;
    bool layout_valid_ = false;

    std::vector<ChapterRowLayout> chapter_rows_;
    int chapters_total_height_px_ = 0;
    core::NoteId chapters_cache_note_id_ = core::kInvalidNoteId;
    std::uint64_t chapters_cache_revision_ = 0;
    core::NoteFormat chapters_cache_format_ = core::NoteFormat::Markdown;
    int chapters_cache_width_px_ = -1;
    float chapters_cache_dpi_scale_ = -1.0f;
    bool chapters_layout_valid_ = false;

    MarkdownRenderer renderer_{nullptr, nullptr, &default_win98_theme()};
    NoteEditorHost editor_host_{};
    NotePaneCallbacks callbacks_{};

    // Cached layout geometry in physical pixels (updated on update_layout).
    RECT middle_panel_px_{};
    RECT chapters_panel_px_{};
    bool show_chapters_panel_ = false;
    RECT header_px_{};
    RECT header_lock_px_{};
    RECT header_title_px_{};
    RECT btn_left_panel_px_{};
    RECT btn_mode_px_{};
    RECT btn_chapters_px_{};
    bool has_chapters_btn_ = false;
    RECT conflict_banner_px_{};
    RECT btn_reload_px_{};
    RECT btn_keep_px_{};
    bool show_conflict_banner_ = false;
    RECT missing_banner_px_{};
    bool show_missing_banner_ = false;
    RECT watcher_banner_px_{};
    bool show_watcher_banner_ = false;
    RECT content_px_{};
    RECT view_area_px_{};
    RECT scrollbar_px_{};
    RECT sb_up_px_{};
    RECT sb_down_px_{};
    RECT sb_track_px_{};
    RECT sb_thumb_px_{};
    bool has_scrollbar_ = false;
    RECT chapters_header_px_{};
    RECT chapters_list_px_{};

    PaneButton pressed_button_ = PaneButton::None;
    bool dragging_thumb_ = false;
    int drag_start_y_px_ = 0;
    float drag_start_scroll_dip_ = 0.0f;
    std::optional<std::size_t> copied_code_block_index_{};
    bool copy_feedback_timer_armed_ = false;

    platform::UniqueGdiObject<HBRUSH> brush_chrome_{};
    platform::UniqueGdiObject<HBRUSH> brush_surface_{};
    platform::UniqueGdiObject<HBRUSH> brush_warn_{};
    platform::UniqueGdiObject<HBRUSH> brush_err_{};
    platform::UniqueGdiObject<HBRUSH> brush_sb_track_{};
    platform::UniqueGdiObject<HPEN> pen_hi_{};
    platform::UniqueGdiObject<HPEN> pen_face_{};
    platform::UniqueGdiObject<HPEN> pen_sh_{};
    platform::UniqueGdiObject<HPEN> pen_dark_{};
    platform::UniqueGdiObject<HPEN> pen_warn_border_{};
    platform::UniqueGdiObject<HFONT> font_ui_{};
    platform::UniqueGdiObject<HFONT> font_ui_bold_{};
};

}  // namespace pin_notes::ui
