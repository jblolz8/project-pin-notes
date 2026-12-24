#pragma once

#include "core/LayoutModel.hpp"
#include "core/NoteStore.hpp"
#include "core/NoteTypes.hpp"
#include "platform/FileWatcher.hpp"
#include "platform/Win32Handles.hpp"
#include "platform/WindowLayerManager.hpp"
#include "ui/ClassicInfoTip.hpp"
#include "ui/NoteListDrag.hpp"
#include "ui/NotePaneView.hpp"
#include "ui/SearchBar.hpp"
#include "ui/Theme.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d2d1.h>
#include <shellapi.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pin_notes::ui {

class AppCoordinator;

// Optional UI dialog overrides so automated tests never block on modal OS dialogs or MessageBoxW.
struct MainWindowDialogHooks {
    std::function<bool(HWND parent, std::wstring_view title, std::wstring_view msg)>
        prompt_confirm_yes_no;
    std::function<int(HWND parent, std::wstring_view title, std::wstring_view msg)>
        prompt_save_discard_cancel;
    std::function<std::optional<std::wstring>(HWND parent)> pick_open_file;
    std::function<std::optional<std::wstring>(HWND parent, std::wstring_view suggested_name)>
        pick_save_file;
    std::function<std::optional<std::wstring>(HWND parent, std::wstring_view current_name)>
        prompt_rename;
    std::function<SHORT(int vk)> get_key_state;
    std::function<void(HWND hwnd, int cmd_show)> on_show_window;
};

// Full 3-panel borderless Win98 Main Window (Left Navigation/Search + Middle NotePaneView +
// .md-only collapsible Chapters Panel).
class MainWindow {
public:
    static constexpr wchar_t kWindowClassName[] = L"PinNotesMainWindowClass";
    static constexpr UINT_PTR kTempAutoSaveTimerId = 3;

    explicit MainWindow(AppCoordinator& coordinator);
    ~MainWindow() noexcept;

    MainWindow(const MainWindow&) = delete;
    MainWindow& operator=(const MainWindow&) = delete;
    MainWindow(MainWindow&&) = delete;
    MainWindow& operator=(MainWindow&&) = delete;

    // Creates the Main Window (passing show_window = false keeps it strictly hidden for tests).
    bool create(HINSTANCE instance,
                UINT single_instance_wakeup_msg = 0,
                bool show_window = true,
                int cmd_show = SW_SHOW);

    void destroy() noexcept;

    // Message-loop shortcut interceptor (catches Ctrl+* even when child RICHEDIT50W/EDIT has focus).
    bool translate_shortcut_message(const MSG& msg);
    // Direct shortcut dispatcher (testable without global GetKeyState).
    bool handle_shortcut(WPARAM vk, bool ctrl, bool shift);

    // Selects a note by NoteId and binds NotePaneView cleanly.
    void select_note(core::NoteId id);

    // Restores or focuses Main Window per PRODUCT_SPEC.md §3.2 (never demotes Desktop-Pinned).
    void restore_or_focus();

    // Applies a LayerMode chosen from the System Tray Window Mode submenu, restoring from
    // Tray-Resident State or minimized state cleanly and persisting session.ini.
    void apply_tray_layer_mode(core::LayerMode target);

    // Prompts Save/Discard/Cancel if any Opened Note is Dirty, then destroys window cleanly.
    bool request_quit();

    // Debounced Temporary Note auto-save timer controls (DEC-020).
    void schedule_temp_auto_save_timer() noexcept;
    void cancel_temp_auto_save_timer() noexcept;
    bool is_temp_auto_save_timer_armed() const noexcept { return temp_auto_save_timer_armed_; }

    // Inline Temporary Note rename control & Opened Note Display Name / Lock Mode actions.
    void begin_inline_rename(core::NoteId note_id);
    bool action_set_note_lock_mode(core::NoteId id, core::NoteLockMode target_mode);
    void action_set_display_name(core::NoteId id);

    // Collapses or restores the Left Panel (Ctrl+B), committing inline rename and persisting state.
    void set_left_panel_collapsed(bool collapsed);
    void toggle_left_panel();
    bool is_left_panel_collapsed() const noexcept { return left_panel_collapsed_; }

    // Offscreen/direct paint helper for WM_PAINT and deterministic headless DIB tests.
    void paint_to_dc(HDC target_dc);

    // Syncs DEC-013 FileWatcher warning banner from FileWatcher::status() (or test override).
    void refresh_watcher_banner();
    void set_watcher_status_override(std::optional<platform::FileWatcherStatus> status_override);
    void set_dialog_hooks(MainWindowDialogHooks hooks);

    // Refreshes viewer & editor typography in place without showing a hidden Tray-Resident window.
    void refresh_viewer_typography() noexcept;
    // Builds the MainWindow View -> Font Size popup menu (shared with TrayController submenu).
    platform::UniqueHMenu build_view_menu() const;

    core::MainWindowState capture_window_state() const noexcept;

    HWND hwnd() const noexcept { return hwnd_; }
    HWND search_edit_hwnd() const noexcept { return search_bar_.edit_hwnd(); }
    SearchBar& search_bar() noexcept { return search_bar_; }
    const SearchBar& search_bar() const noexcept { return search_bar_; }
    ClassicInfoTip& info_tip() noexcept { return info_tip_; }
    const ClassicInfoTip& info_tip() const noexcept { return info_tip_; }
    HWND rename_edit_hwnd() const noexcept { return rename_edit_; }
    core::NoteId renaming_note_id() const noexcept { return renaming_note_id_; }
    core::LayerMode layer_mode() const noexcept { return layer_manager_.requested_layer(); }
    NotePaneView& note_pane() noexcept { return note_pane_; }
    const NotePaneView& note_pane() const noexcept { return note_pane_; }
    const std::vector<core::NoteId>& filtered_note_ids() const noexcept {
        return filtered_note_ids_;
    }
    const std::vector<core::NoteId>& filtered_temp_ids() const noexcept {
        return filtered_temp_ids_;
    }
    const std::vector<core::NoteId>& filtered_opened_ids() const noexcept {
        return filtered_opened_ids_;
    }
    std::optional<RECT> note_row_rect_px(core::NoteId id) const noexcept;
    const RECT& left_list_rect_px() const noexcept { return left_list_px_; }
    const RECT& file_button_rect_px() const noexcept { return btn_file_px_; }
    const RECT& view_button_rect_px() const noexcept { return btn_view_px_; }
    const RECT& new_temp_button_rect_px() const noexcept { return btn_new_temp_px_; }
    int left_panel_width_dip() const noexcept { return left_panel_width_dip_; }
    int chapters_panel_width_dip() const noexcept { return chapters_panel_width_dip_; }
    const RECT& left_splitter_hit_rect_px() const noexcept { return left_splitter_hit_px_; }
    const RECT& chapters_splitter_hit_rect_px() const noexcept { return chapters_splitter_hit_px_; }
    bool is_dragging_splitter() const noexcept {
        return dragging_splitter_ != SplitterDragKind::None;
    }
    bool is_dragging_note() const noexcept { return note_drag_.phase == NoteDragPhase::Active; }
    bool is_note_drag_pending() const noexcept {
        return note_drag_.phase == NoteDragPhase::Pending;
    }
    core::NoteId dragged_note_id() const noexcept { return note_drag_.note_id; }
    int drag_indicator_y_px() const noexcept { return note_drag_.target.indicator_y_px; }
    bool is_drag_target_no_op() const noexcept { return note_drag_.target.is_no_op; }
    std::size_t drag_target_index() const noexcept {
        return note_drag_.target.target_index_within_kind;
    }
    bool is_suppressing_next_rbutton_up() const noexcept { return suppress_next_rbutton_up_; }
    bool wants_splitter_cursor(int x_px, int y_px) const noexcept;
    core::RectPx title_button_rect_px(std::size_t index) const noexcept {
        return (index < caption_buttons_.size()) ? caption_buttons_[index].rect : core::RectPx{};
    }

private:
    static constexpr std::uint16_t kEditorControlId = 1001;
    static constexpr std::uint16_t kSearchEditControlId = 1002;
    static constexpr std::uint16_t kRenameEditControlId = 1003;
    static constexpr UINT_PTR kFileWatcherDebounceTimerId = 1;
    static constexpr UINT_PTR kFileWatcherRetryTimerId = 2;
    static_assert(NotePaneView::kCodeCopyFeedbackTimerId != kFileWatcherDebounceTimerId,
                  "NotePaneView copy-feedback timer collides with FileWatcher debounce timer");
    static_assert(NotePaneView::kCodeCopyFeedbackTimerId != kFileWatcherRetryTimerId,
                  "NotePaneView copy-feedback timer collides with FileWatcher retry timer");
    static_assert(NotePaneView::kCodeCopyFeedbackTimerId != kTempAutoSaveTimerId,
                  "NotePaneView copy-feedback timer collides with temp auto-save timer");

    enum class TitleButtonId : std::size_t {
        LayerNormal = 0,
        LayerTop = 1,
        LayerDesktop = 2,
        Minimize = 3,
        Maximize = 4,
        Close = 5,
        Count = 6,
    };

    enum class SplitterDragKind {
        None,
        Left,
        Chapters,
    };

    enum class NoteDragPhase {
        None,
        Pending,
        Active,
    };

    struct NoteDragState {
        NoteDragPhase phase = NoteDragPhase::None;
        core::NoteId note_id = core::kInvalidNoteId;
        core::NoteKind note_kind = core::NoteKind::Temporary;
        std::size_t source_index = 0;
        int start_x_px = 0;
        int start_y_px = 0;
        NoteReorderTarget target{};
    };

    struct ListRowHit {
        core::NoteId note_id = core::kInvalidNoteId;
        RECT rect_px{};
        bool is_temp = false;
        std::size_t index_within_kind = 0;
    };

    static LRESULT CALLBACK static_wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);
    static LRESULT CALLBACK rename_edit_subclass_proc(HWND hwnd,
                                                      UINT msg,
                                                      WPARAM wparam,
                                                      LPARAM lparam);

    LRESULT wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);

    void rebuild_gdi_resources(float dpi_scale) noexcept;
    void reload_titlebar_icon(float dpi_scale) noexcept;
    bool ensure_back_buffer(HDC ref_dc, int width, int height) noexcept;
    void release_back_buffer() noexcept;
    void ensure_dc_render_target() noexcept;

    void recompute_layout(bool defer_children, bool rebuild_view_layout = true);
    void recompute_left_panel_layout(float scale);
    void refresh_filtered_lists();
    void handle_store_event(const core::NoteEvent& ev);

    void paint_title_bar(HDC dc,
                         const core::MainWindowLayout& layout,
                         float scale,
                         bool zoomed) const noexcept;
    void paint_left_panel(HDC dc,
                          const core::MainWindowLayout& layout,
                          float scale) const noexcept;

    int hit_title_button(int x_px, int y_px) const noexcept;
    void trigger_title_button(TitleButtonId id);
    const ListRowHit* hit_list_row(int x_px, int y_px) const noexcept;
    void update_hover_tooltip(int x_px, int y_px);
    void update_splitter_drag(int x_px);
    bool abort_splitter_drag_state() noexcept;
    void cancel_splitter_drag();
    void update_note_drag_target(int pointer_y_px);
    void cancel_note_drag() noexcept;
    void navigate_filtered_notes(int delta);
    void focus_active_note() noexcept;

    void show_file_menu();
    void show_view_menu();
    void show_note_context_menu(core::NoteId note_id, bool is_temp, int screen_x, int screen_y);
    void launch_inline_edit(core::NoteId note_id,
                            std::wstring_view initial_text,
                            bool is_display_alias);
    void commit_inline_rename(bool apply);
    void update_window_title() noexcept;

    void action_new_temporary_note();
    void action_open_file();
    bool action_save_note(core::NoteId id);
    bool action_save_note_as(core::NoteId id);
    bool action_close_opened_note(core::NoteId id);
    void action_delete_temporary_note(core::NoteId id);
    void handle_drop_files(HDROP hdrop);

    bool confirm_yes_no(std::wstring_view title, std::wstring_view msg) const;
    int prompt_save_discard_cancel(std::wstring_view title, std::wstring_view msg) const;
    std::optional<std::wstring> pick_open_file_path() const;
    std::optional<std::wstring> pick_save_file_path(std::wstring_view suggested_name) const;

    AppCoordinator& coordinator_;
    HINSTANCE instance_ = nullptr;
    HWND hwnd_ = nullptr;
    SearchBar search_bar_{};
    ClassicInfoTip info_tip_{};
    HWND rename_edit_ = nullptr;
    WNDPROC rename_orig_proc_ = nullptr;
    core::NoteId renaming_note_id_ = core::kInvalidNoteId;
    bool renaming_display_alias_ = false;
    std::wstring cached_caption_{L"Pin Notes"};

    HICON fallback_small_icon_ = nullptr;
    platform::UniqueHIcon titlebar_icon_{};
    int titlebar_icon_px_ = 16;

    UINT taskbar_created_msg_ = 0;
    UINT single_instance_wakeup_msg_ = 0;
    bool active_ = true;
    bool allow_quit_ = false;
    bool quit_state_cached_ = false;
    bool temp_auto_save_timer_armed_ = false;
    bool left_panel_collapsed_ = false;
    int left_panel_width_dip_ = core::kDefaultLeftPanelWidthDip;
    int chapters_panel_width_dip_ = core::kDefaultChaptersPanelWidthDip;
    bool tracking_mouse_leave_ = false;
    int pressed_title_button_ = -1;
    bool pressed_file_btn_ = false;
    bool pressed_view_btn_ = false;
    bool pressed_new_btn_ = false;
    SplitterDragKind dragging_splitter_ = SplitterDragKind::None;
    int splitter_drag_start_x_px_ = 0;
    int splitter_drag_start_width_dip_ = 0;
    bool splitter_drag_chapters_was_shown_ = false;
    NoteDragState note_drag_{};
    bool suppress_next_rbutton_up_ = false;

    platform::WindowLayerManager layer_manager_{nullptr, false};
    core::SubscriptionId store_sub_id_ = core::kInvalidSubscriptionId;
    NotePaneView note_pane_{};

    std::string search_query_utf8_;
    std::vector<core::NoteId> filtered_note_ids_;
    std::vector<core::NoteId> filtered_temp_ids_;
    std::vector<core::NoteId> filtered_opened_ids_;
    std::vector<ListRowHit> list_row_hits_;
    int left_scroll_y_px_ = 0;
    int left_content_height_px_ = 0;
    bool show_left_panel_ = false;
    bool show_chapters_panel_ = false;
    RECT left_splitter_hit_px_{};
    RECT chapters_splitter_hit_px_{};

    std::array<ClassicCaptionButtonSpec, static_cast<std::size_t>(TitleButtonId::Count)>
        caption_buttons_{};
    std::array<core::RectPx, static_cast<std::size_t>(TitleButtonId::Count)>
        interactive_caption_rects_{};

    RECT left_panel_px_{};
    RECT left_header_px_{};
    RECT btn_file_px_{};
    RECT btn_view_px_{};
    RECT search_well_px_{};
    RECT left_list_px_{};
    RECT temp_hdr_px_{};
    RECT open_hdr_px_{};
    RECT btn_new_temp_draw_px_{};
    RECT btn_new_temp_px_{};

    std::optional<platform::FileWatcherStatus> watcher_status_override_{};
    MainWindowDialogHooks dialog_hooks_{};

    platform::UniqueComPtr<ID2D1DCRenderTarget> dc_rt_{};
    platform::UniqueMemoryDc back_dc_{};
    platform::UniqueGdiObject<HBITMAP> back_dib_{};
    HGDIOBJ back_old_bmp_ = nullptr;
    int back_width_ = 0;
    int back_height_ = 0;

    platform::UniqueGdiObject<HBRUSH> brush_chrome_{};
    platform::UniqueGdiObject<HBRUSH> brush_surface_{};
    platform::UniqueGdiObject<HBRUSH> brush_list_bg_{};
    platform::UniqueGdiObject<HBRUSH> brush_sel_bg_{};
    platform::UniqueGdiObject<HPEN> pen_hi_{};
    platform::UniqueGdiObject<HPEN> pen_face_{};
    platform::UniqueGdiObject<HPEN> pen_sh_{};
    platform::UniqueGdiObject<HPEN> pen_dark_{};
    platform::UniqueGdiObject<HPEN> pen_frame_dark_{};
    platform::UniqueGdiObject<HFONT> font_ui_{};
    platform::UniqueGdiObject<HFONT> font_ui_bold_{};
};

}  // namespace pin_notes::ui
