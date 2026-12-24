#pragma once

#include "core/FileSyncPolicy.hpp"
#include "core/NoteStore.hpp"
#include "core/NoteTypes.hpp"
#include "core/SessionPersistence.hpp"
#include "platform/FileWatcher.hpp"
#include "platform/TrayController.hpp"
#include "platform/Win32Handles.hpp"
#include "ui/FontLoader.hpp"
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
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace pin_notes::ui {

inline constexpr UINT kTempAutoSaveDebounceMs = 400;
inline constexpr UINT kTempAutoSaveRetryMs = 2000;
inline constexpr std::string_view kSessionManifestBackupRelPath = "session.ini.bak";

class MainWindow;
class PopOutWindow;

enum class ViewerZoomAction {
    None,
    StepUp,
    StepDown,
    Reset,
};

constexpr ViewerZoomAction classify_viewer_zoom_shortcut(WPARAM vk,
                                                         bool ctrl,
                                                         bool shift) noexcept {
    if (!ctrl) {
        return ViewerZoomAction::None;
    }
    if (shift) {
        return (vk == VK_OEM_PLUS) ? ViewerZoomAction::StepUp : ViewerZoomAction::None;
    }
    switch (vk) {
        case VK_OEM_PLUS:
        case VK_ADD:
            return ViewerZoomAction::StepUp;
        case VK_OEM_MINUS:
        case VK_SUBTRACT:
            return ViewerZoomAction::StepDown;
        case '0':
        case VK_NUMPAD0:
            return ViewerZoomAction::Reset;
        default:
            return ViewerZoomAction::None;
    }
}

enum class OpenFileStatus {
    Ok,
    AlreadyOpen,
    NotFound,
    InvalidUtf8,
    InvalidPath,
    ReadError,
};

struct OpenFileOutcome {
    OpenFileStatus status = OpenFileStatus::ReadError;
    core::NoteId note_id = core::kInvalidNoteId;
    std::string error;
};

enum class SaveNoteStatus {
    Saved,
    NeedsSaveAs,
    ReadOnly,
    InvalidNote,
    WriteFailed,
};

struct SaveNoteOutcome {
    SaveNoteStatus status = SaveNoteStatus::InvalidNote;
    std::string error;
};

struct SaveAsOutcome {
    bool ok = false;
    core::SaveAsCommitResult commit{};
    std::string error;
};

struct WatcherProcessResult {
    std::size_t processed_count = 0;
    bool needs_retry = false;
};

// Injectable OS/persistence seams so automated tests stay 100% sandboxed and non-blocking.
struct CoordinatorServices {
    core::SessionIO session_io{};
    std::function<bool()> is_startup_enabled;
    std::function<bool(bool enabled, std::wstring_view exe_path)> set_startup_enabled;
    std::function<std::wstring()> get_exe_path;
    std::function<void(HWND parent, std::wstring_view title, std::wstring_view msg, UINT flags)>
        show_message_box;
    std::function<bool(std::string_view href)> open_hyperlink;
    std::function<std::uint64_t()> now_ms;
    bool enable_tray = true;
    bool enable_file_watcher = true;
};

// Centralized application controller owning NoteStore, persistence, FileWatcher, TrayController,
// shared Direct2D/DirectWrite/FontLoader resources, MainWindow, and clean Slice 3.5 PopOut hooks.
class AppCoordinator {
public:
    explicit AppCoordinator(CoordinatorServices services = {});
    ~AppCoordinator() noexcept;

    AppCoordinator(const AppCoordinator&) = delete;
    AppCoordinator& operator=(const AppCoordinator&) = delete;
    AppCoordinator(AppCoordinator&&) = delete;
    AppCoordinator& operator=(AppCoordinator&&) = delete;

    // Initializes shared ID2D1Factory, IDWriteFactory, and bundled FontLoader.
    bool init_graphics();

    // Runs the full desktop application lifecycle (hydrates session, creates MainWindow, pumps loop).
    int run(HINSTANCE instance, int cmd_show, UINT single_instance_wakeup_msg);

    // Session load & hydration (preserves OpenedNoteEntry::id verbatim).
    core::SessionLoadResult load_and_hydrate_session(
        std::vector<std::string>* warnings_out = nullptr);
    void hydrate_session_notes(const core::SessionSnapshot& snapshot,
                               std::vector<std::string>* warnings_out = nullptr,
                               bool persist_default_note = true);

    core::SessionSnapshot build_session_snapshot() const;
    core::SessionSaveResult save_session_manifest();
    void cache_main_window_state(core::MainWindowState state) noexcept;

    // Centralized mutating note & filesystem side effects.
    core::NoteId create_temporary_note();
    bool rename_temporary_note(core::NoteId id, std::string_view new_title);
    bool delete_temporary_note(core::NoteId id);

    OpenFileOutcome open_file_from_path(std::string_view abs_path_utf8);
    OpenFileOutcome open_file_from_wide_path(std::wstring_view abs_path_wide);
    bool close_opened_note(core::NoteId id);
    bool set_note_lock_mode(core::NoteId id, core::NoteLockMode mode);
    bool set_note_display_alias(core::NoteId id, std::string_view raw_alias);

    std::uint64_t edit_note_body(core::NoteId id, std::string restored_utf8_body);
    bool flush_pending_temp_saves();
    bool has_pending_temp_saves() const noexcept { return !pending_temp_saves_.empty(); }
    core::CheckboxToggleResult toggle_checkbox(core::NoteId id,
                                               std::uint64_t expected_rev,
                                               std::size_t mark_offset);

    SaveNoteOutcome save_note(core::NoteId id);
    std::optional<core::NoteId> preview_save_as_collision(
        core::NoteId source_id, std::string_view dest_abs_path_utf8) const;
    SaveAsOutcome save_note_as(core::NoteId id, std::string_view dest_abs_path_utf8);
    bool reload_note_from_disk(core::NoteId id);
    bool keep_local_edits(core::NoteId id);
    bool open_hyperlink(std::string_view href) const;

    // FileWatcher synchronization & event draining.
    void sync_file_watcher();
    WatcherProcessResult process_file_watcher_events(std::uint64_t now_ms);
    WatcherProcessResult process_dirty_keys(std::span<const std::string> dirty_keys,
                                            std::uint64_t now_ms);

    // Run-on-startup toggle with DEC-014 policy-blocked feedback alert.
    bool is_run_on_startup_enabled() const;
    bool toggle_run_on_startup(HWND parent_hwnd);

    // Single-source viewer typography preset mutation (persists session.ini & live-refreshes
    // MainWindow silently without showing it plus all live PopOutWindows).
    int viewer_font_size_dip() const noexcept;
    bool set_viewer_font_size_dip(int dip);
    bool step_viewer_font_size(int delta);

    // Pop-Out Note Window lifecycle, multi-window shortcut routing & session integration.
    PopOutWindow* open_or_focus_popout(core::NoteId id,
                                       const core::PopOutWindowState* initial_state = nullptr,
                                       bool show_window = true);
    bool close_popout_for_note(core::NoteId id);
    std::size_t restore_pending_popouts(HINSTANCE instance = nullptr, bool show_windows = true);
    void prepare_for_quit();
    void close_all_popouts();
    bool translate_shortcut_message(const MSG& msg);
    void notify_popout_destroyed(core::NoteId id, PopOutWindow* popout);
    void reap_retired_popouts() noexcept;
    void refresh_popout_watcher_banners();

    PopOutWindow* find_popout(core::NoteId id) const noexcept;
    std::size_t popout_count() const noexcept { return popouts_.size(); }
    std::size_t retired_popout_count() const noexcept { return retired_popouts_.size(); }

    void register_main_window(MainWindow* win) noexcept;
    void unregister_main_window(MainWindow* win) noexcept;

    // Optional Pop-Out hook overrides (retained for test/extension seams).
    void set_popout_hooks(
        std::function<void(core::NoteId)> on_open_or_focus_popout,
        std::function<void(core::NoteId)> on_close_popout_for_note,
        std::function<std::vector<core::PopOutWindowState>()> collect_popout_states);
    void request_open_or_focus_popout(core::NoteId id);

    void set_active_note_id(core::NoteId id);
    core::NoteId active_note_id() const noexcept;

    core::NoteStore& store() noexcept { return store_; }
    const core::NoteStore& store() const noexcept { return store_; }
    core::SelfWriteTracker& self_write_tracker() noexcept { return self_write_tracker_; }
    platform::FileWatcher& file_watcher() noexcept { return file_watcher_; }
    const platform::FileWatcher& file_watcher() const noexcept { return file_watcher_; }
    platform::TrayController& tray_controller() noexcept { return tray_controller_; }
    const Theme& theme() const noexcept { return theme_; }
    ID2D1Factory* d2d_factory() const noexcept { return d2d_factory_.get(); }
    IDWriteFactory* dwrite_factory() const noexcept { return dwrite_factory_.get(); }
    const FontLoader& font_loader() const noexcept { return font_loader_; }
    const core::MainWindowState& loaded_main_window_state() const noexcept {
        return loaded_main_window_state_;
    }
    const std::vector<core::PopOutWindowState>& pending_popout_states() const noexcept {
        return pending_popout_states_;
    }
    bool tray_enabled() const noexcept { return services_.enable_tray; }
    bool file_watcher_enabled() const noexcept { return services_.enable_file_watcher; }
    std::uint64_t current_time_ms() const;

    void notify_user_message(HWND parent,
                             std::wstring_view title,
                             std::wstring_view message,
                             UINT flags) const;

    static bool parent_directory_exists(std::wstring_view file_path_wide) noexcept;

private:
    static std::string resolve_canonical_key_for_path(std::string_view utf8_path,
                                                      std::wstring_view wide_path);
    void ensure_valid_active_note() noexcept;
    void schedule_temp_auto_save_timer() noexcept;
    void cancel_temp_auto_save_timer() noexcept;
    void erase_pending_popout_state(core::NoteId id) noexcept;
    void erase_popout_order(core::NoteId id) noexcept;
    std::vector<core::PopOutWindowState> collect_live_popout_states() const;

    CoordinatorServices services_{};
    core::NoteStore store_{};
    core::SelfWriteTracker self_write_tracker_{};
    platform::FileWatcher file_watcher_{};
    platform::TrayController tray_controller_{};
    Theme theme_ = default_win98_theme();

    platform::UniqueComPtr<ID2D1Factory> d2d_factory_{};
    platform::UniqueComPtr<IDWriteFactory> dwrite_factory_{};
    FontLoader font_loader_{};
    HINSTANCE instance_ = nullptr;
    std::unique_ptr<MainWindow> main_window_{};
    MainWindow* registered_main_window_ = nullptr;

    std::unordered_map<core::NoteId, std::unique_ptr<PopOutWindow>> popouts_;
    std::vector<core::NoteId> popout_order_{};
    std::vector<std::unique_ptr<PopOutWindow>> retired_popouts_;
    std::vector<core::PopOutWindowState> cached_popout_states_{};
    bool popouts_cached_for_quit_ = false;
    bool quit_manifest_saved_ = false;
    int suppress_popout_manifest_save_depth_ = 0;

    core::NoteId active_note_id_ = core::kInvalidNoteId;
    core::MainWindowState loaded_main_window_state_{};
    std::vector<core::PopOutWindowState> pending_popout_states_{};
    std::unordered_set<std::string> pending_retry_keys_{};
    std::unordered_set<core::NoteId> pending_temp_saves_{};
    bool pending_manifest_backup_ = false;
    std::optional<std::string> pending_manifest_backup_bytes_{};

    std::function<void(core::NoteId)> on_open_or_focus_popout_{};
    std::function<void(core::NoteId)> on_close_popout_for_note_{};
    std::function<std::vector<core::PopOutWindowState>()> collect_popout_states_{};
};

}  // namespace pin_notes::ui
