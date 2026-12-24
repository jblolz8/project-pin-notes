#pragma once

#include "core/LayoutModel.hpp"
#include "core/NoteStore.hpp"
#include "core/NoteTypes.hpp"
#include "platform/Win32Handles.hpp"
#include "platform/WindowLayerManager.hpp"
#include "ui/ClassicInfoTip.hpp"
#include "ui/NotePaneView.hpp"
#include "ui/Theme.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d2d1.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace pin_notes::ui {

class AppCoordinator;

// Injectable UI dialog/input overrides so automated Pop-Out tests never block on OS dialogs.
struct PopOutDialogHooks {
    std::function<bool(HWND parent, std::wstring_view title, std::wstring_view msg)>
        prompt_confirm_yes_no;
    std::function<std::optional<std::wstring>(HWND parent, std::wstring_view suggested_name)>
        pick_save_file;
    std::function<SHORT(int vk)> get_key_state;
};

// Standalone 2-panel borderless Win98 Pop-Out Note Window (Middle Panel + .md-only collapsible
// Chapters Panel). Ignores file drag-and-drop and maintains an independent LayerMode & lifecycle.
class PopOutWindow {
public:
    static constexpr wchar_t kWindowClassName[] = L"PinNotesPopOutWindowClass";

    explicit PopOutWindow(AppCoordinator& coordinator);
    ~PopOutWindow() noexcept;

    PopOutWindow(const PopOutWindow&) = delete;
    PopOutWindow& operator=(const PopOutWindow&) = delete;
    PopOutWindow(PopOutWindow&&) = delete;
    PopOutWindow& operator=(PopOutWindow&&) = delete;

    // Creates the Pop-Out Window bound to note_id (show_window = false keeps it hidden for tests).
    bool create(HINSTANCE instance,
                core::NoteId note_id,
                const core::PopOutWindowState* initial_state = nullptr,
                bool show_window = true,
                int cmd_show = SW_SHOW);

    void destroy() noexcept;

    // Restores if minimized and brings forward when Normal/AlwaysOnTop without demoting DesktopPinned.
    void focus_existing();

    // Message-loop shortcut interceptor (catches Ctrl+* even when child RICHEDIT50W has focus).
    bool translate_shortcut_message(const MSG& msg);
    // Direct shortcut dispatcher (testable without global GetKeyState).
    bool handle_shortcut(WPARAM vk, bool ctrl, bool shift);

    // Offscreen/direct paint helper for WM_PAINT and deterministic headless DIB tests.
    void paint_to_dc(HDC target_dc);

    void refresh_watcher_banner();
    void refresh_viewer_typography() noexcept;
    void set_dialog_hooks(PopOutDialogHooks hooks);

    core::PopOutWindowState capture_window_state() const noexcept;

    HWND hwnd() const noexcept { return hwnd_; }
    core::NoteId note_id() const noexcept { return note_id_; }
    core::LayerMode layer_mode() const noexcept { return layer_manager_.requested_layer(); }
    bool shows_chapters_panel() const noexcept;
    int chapters_panel_width_dip() const noexcept { return chapters_panel_width_dip_; }
    const RECT& chapters_splitter_hit_rect_px() const noexcept { return chapters_splitter_hit_px_; }
    bool is_dragging_splitter() const noexcept { return dragging_chapters_splitter_; }
    bool wants_splitter_cursor(int x_px, int y_px) const noexcept;
    NotePaneView& note_pane() noexcept { return note_pane_; }
    const NotePaneView& note_pane() const noexcept { return note_pane_; }
    bool is_in_dispatch() const noexcept { return dispatch_depth_ > 0; }
    ClassicInfoTip& info_tip() noexcept { return info_tip_; }
    const ClassicInfoTip& info_tip() const noexcept { return info_tip_; }
    core::RectPx title_button_rect_px(std::size_t index) const noexcept {
        return (index < caption_buttons_.size()) ? caption_buttons_[index].rect : core::RectPx{};
    }

private:
    static constexpr std::uint16_t kEditorControlId = 1001;

    enum class TitleButtonId : std::size_t {
        LayerNormal = 0,
        LayerTop = 1,
        LayerDesktop = 2,
        Minimize = 3,
        Maximize = 4,
        Close = 5,
        Count = 6,
    };

    struct DispatchGuard {
        PopOutWindow& self;
        explicit DispatchGuard(PopOutWindow& s) noexcept : self(s) { ++self.dispatch_depth_; }
        ~DispatchGuard() noexcept { --self.dispatch_depth_; }
        DispatchGuard(const DispatchGuard&) = delete;
        DispatchGuard& operator=(const DispatchGuard&) = delete;
    };

    static LRESULT CALLBACK static_wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);
    LRESULT wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);

    void rebuild_gdi_resources(float dpi_scale) noexcept;
    void reload_titlebar_icon(float dpi_scale) noexcept;
    bool ensure_back_buffer(HDC ref_dc, int width, int height) noexcept;
    void release_back_buffer() noexcept;
    void ensure_dc_render_target() noexcept;

    void recompute_layout(bool defer_children, bool rebuild_view_layout = true);
    void update_window_title() noexcept;
    void handle_store_event(const core::NoteEvent& ev);

    void paint_title_bar(HDC dc,
                         const core::PopOutWindowLayout& layout,
                         float scale,
                         bool zoomed) const noexcept;

    int hit_title_button(int x_px, int y_px) const noexcept;
    void trigger_title_button(TitleButtonId id);
    void update_hover_tooltip(int x_px, int y_px);
    void update_splitter_drag(int x_px);
    bool abort_splitter_drag_state() noexcept;
    void cancel_splitter_drag();

    void request_close();
    bool action_save_note();
    bool action_save_note_as();

    AppCoordinator& coordinator_;
    HINSTANCE instance_ = nullptr;
    HWND hwnd_ = nullptr;
    core::NoteId note_id_ = core::kInvalidNoteId;
    core::WindowBounds last_bounds_{160, 160, 520, 480};
    std::wstring cached_caption_{L"Pin Notes"};

    HICON fallback_small_icon_ = nullptr;
    platform::UniqueHIcon titlebar_icon_{};
    int titlebar_icon_px_ = 16;

    UINT taskbar_created_msg_ = 0;
    bool active_ = true;
    bool tracking_mouse_leave_ = false;
    int pressed_title_button_ = -1;
    int dispatch_depth_ = 0;
    int chapters_panel_width_dip_ = core::kDefaultChaptersPanelWidthDip;
    bool show_chapters_panel_ = false;
    RECT chapters_splitter_hit_px_{};
    bool dragging_chapters_splitter_ = false;
    int splitter_drag_start_x_px_ = 0;
    int splitter_drag_start_width_dip_ = 0;

    platform::WindowLayerManager layer_manager_{nullptr, false};
    core::SubscriptionId store_sub_id_ = core::kInvalidSubscriptionId;
    NotePaneView note_pane_{};
    ClassicInfoTip info_tip_{};

    std::array<ClassicCaptionButtonSpec, static_cast<std::size_t>(TitleButtonId::Count)>
        caption_buttons_{};
    std::array<core::RectPx, static_cast<std::size_t>(TitleButtonId::Count)>
        interactive_caption_rects_{};

    PopOutDialogHooks dialog_hooks_{};

    platform::UniqueComPtr<ID2D1DCRenderTarget> dc_rt_{};
    platform::UniqueMemoryDc back_dc_{};
    platform::UniqueGdiObject<HBITMAP> back_dib_{};
    HGDIOBJ back_old_bmp_ = nullptr;
    int back_width_ = 0;
    int back_height_ = 0;

    platform::UniqueGdiObject<HBRUSH> brush_chrome_{};
    platform::UniqueGdiObject<HBRUSH> brush_surface_{};
    platform::UniqueGdiObject<HPEN> pen_hi_{};
    platform::UniqueGdiObject<HPEN> pen_face_{};
    platform::UniqueGdiObject<HPEN> pen_sh_{};
    platform::UniqueGdiObject<HPEN> pen_dark_{};
    platform::UniqueGdiObject<HPEN> pen_frame_dark_{};
    platform::UniqueGdiObject<HFONT> font_ui_{};
    platform::UniqueGdiObject<HFONT> font_ui_bold_{};
};

}  // namespace pin_notes::ui
