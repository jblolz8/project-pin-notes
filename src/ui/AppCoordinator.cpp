#include "ui/AppCoordinator.hpp"

#include "core/TextUtils.hpp"
#include "platform/AppPaths.hpp"
#include "platform/ShellLaunch.hpp"
#include "platform/StartupRegistry.hpp"
#include "platform/Utf8Win32.hpp"
#include "ui/MainWindow.hpp"
#include "ui/PopOutWindow.hpp"

#include <algorithm>
#include <cmath>
#include <unordered_set>
#include <utility>

namespace pin_notes::ui {

namespace {

struct ScopedSuppressManifestSave {
    int& depth;
    explicit ScopedSuppressManifestSave(int& d) noexcept : depth(d) { ++depth; }
    ~ScopedSuppressManifestSave() noexcept { --depth; }
    ScopedSuppressManifestSave(const ScopedSuppressManifestSave&) = delete;
    ScopedSuppressManifestSave& operator=(const ScopedSuppressManifestSave&) = delete;
};

void push_warning(std::vector<std::string>* out, std::string msg) {
    if (out != nullptr) {
        out->push_back(std::move(msg));
    }
}

bool has_valid_session_io(const core::SessionIO& io) noexcept {
    return static_cast<bool>(io.read_bytes) && static_cast<bool>(io.write_atomic) &&
           static_cast<bool>(io.remove);
}

bool is_empty_session_io(const core::SessionIO& io) noexcept {
    return !static_cast<bool>(io.read_bytes) && !static_cast<bool>(io.write_atomic) &&
           !static_cast<bool>(io.remove);
}

std::string_view strip_leading_utf8_boms(std::string_view text) noexcept {
    while (true) {
        const core::BomSplitResult split = core::split_utf8_bom(text);
        if (!split.has_bom) {
            return split.body;
        }
        text = split.body;
    }
}

core::NoteId find_fallback_note_id(const core::NoteStore& store, core::NoteId excluding_id) noexcept {
    for (const core::NoteRecord& rec : store.notes()) {
        if (rec.id != excluding_id) {
            return rec.id;
        }
    }
    return core::kInvalidNoteId;
}

}  // namespace

AppCoordinator::AppCoordinator(CoordinatorServices services)
    : services_(std::move(services)), full_temp_flush_needed_(true) {
    if (is_empty_session_io(services_.session_io)) {
        if (auto root = platform::resolve_appdata_root(); root.has_value()) {
            services_.session_io = platform::make_session_io(std::move(*root));
        }
    }
    if (!services_.is_startup_enabled) {
        services_.is_startup_enabled = []() { return platform::is_run_on_startup_enabled(); };
    }
    if (!services_.set_startup_enabled) {
        services_.set_startup_enabled = [](bool enabled, std::wstring_view exe_path) {
            return platform::set_run_on_startup(enabled, exe_path);
        };
    }
    if (!services_.get_exe_path) {
        services_.get_exe_path = []() { return platform::get_current_exe_path(); };
    }
    if (!services_.show_message_box) {
        services_.show_message_box = [](HWND parent, std::wstring_view title,
                                        std::wstring_view msg, UINT flags) {
            std::wstring t(title);
            std::wstring m(msg);
            ::MessageBoxW(parent, m.c_str(), t.c_str(), flags);
        };
    }
    if (!services_.open_hyperlink) {
        services_.open_hyperlink = [](std::string_view href) {
            return platform::open_hyperlink(href);
        };
    }
    if (!services_.now_ms) {
        services_.now_ms = []() -> std::uint64_t { return ::GetTickCount64(); };
    }
}

AppCoordinator::~AppCoordinator() noexcept {
    file_watcher_.stop();
    tray_controller_.shutdown();
    close_all_popouts();
    main_window_.reset();
    reap_retired_popouts();
    font_loader_.unload();
}

bool AppCoordinator::init_graphics() {
    if (!d2d_factory_) {
        const HRESULT hr = ::D2D1CreateFactory(
            D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory), nullptr,
            d2d_factory_.put_void());
        if (FAILED(hr) || !d2d_factory_) {
            return false;
        }
    }
    if (!dwrite_factory_) {
        platform::UniqueComPtr<IUnknown> raw{};
        const HRESULT hr = ::DWriteCreateFactory(
            DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), raw.put());
        if (FAILED(hr) || !raw) {
            return false;
        }
        dwrite_factory_.reset(static_cast<IDWriteFactory*>(raw.release()));
    }
    (void)font_loader_.load_default(dwrite_factory_.get());
    return true;
}

int AppCoordinator::run(HINSTANCE instance, int cmd_show, UINT single_instance_wakeup_msg) {
    instance_ = (instance != nullptr) ? instance : ::GetModuleHandleW(nullptr);
    if (!init_graphics()) {
        return 1;
    }

    (void)load_and_hydrate_session();

    main_window_ = std::make_unique<MainWindow>(*this);
    const bool start_visible =
        loaded_main_window_state_.visible || !services_.enable_tray;
    if (!main_window_->create(instance_, single_instance_wakeup_msg, start_visible, cmd_show)) {
        main_window_.reset();
        return 1;
    }

    if (services_.enable_file_watcher && main_window_->hwnd() != nullptr) {
        (void)file_watcher_.start(main_window_->hwnd(), platform::kDefaultFileWatcherNotifyMessage);
        sync_file_watcher();
        main_window_->refresh_watcher_banner();
    }

    (void)restore_pending_popouts(instance_, true);

    MSG msg{};
    while (::GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (translate_shortcut_message(msg)) {
            reap_retired_popouts();
            continue;
        }
        ::TranslateMessage(&msg);
        ::DispatchMessageW(&msg);
        reap_retired_popouts();
    }

    if (!popouts_cached_for_quit_) {
        prepare_for_quit();
    }
    if (!quit_manifest_saved_) {
        (void)save_session_manifest();
    }
    file_watcher_.stop();
    tray_controller_.shutdown();
    close_all_popouts();
    main_window_.reset();
    reap_retired_popouts();
    return static_cast<int>(msg.wParam);
}

std::string AppCoordinator::resolve_canonical_key_for_path(std::string_view utf8_path,
                                                           std::wstring_view wide_path) {
    if (!wide_path.empty()) {
        if (auto final_u8 = platform::resolve_final_path_utf8(wide_path);
            final_u8.has_value() && !final_u8->empty()) {
            std::string key = core::canonicalize_windows_path_key_utf8(*final_u8);
            if (!key.empty()) {
                return key;
            }
        }
    }
    return core::canonicalize_windows_path_key_utf8(utf8_path);
}

bool AppCoordinator::parent_directory_exists(std::wstring_view file_path_wide) noexcept {
    const auto parent = platform::parent_directory_wide(file_path_wide);
    if (!parent.has_value() || parent->empty()) {
        return false;
    }
    const DWORD attrs = ::GetFileAttributesW(parent->c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

void AppCoordinator::ensure_valid_active_note() noexcept {
    if (active_note_id_ != core::kInvalidNoteId && store_.find(active_note_id_) != nullptr) {
        return;
    }
    if (!store_.notes().empty()) {
        active_note_id_ = store_.notes().front().id;
    } else {
        active_note_id_ = core::kInvalidNoteId;
    }
}

void AppCoordinator::schedule_temp_auto_save_timer() noexcept {
    MainWindow* active_mw = main_window_ ? main_window_.get() : registered_main_window_;
    if (active_mw != nullptr) {
        active_mw->schedule_temp_auto_save_timer();
    }
}

void AppCoordinator::cancel_temp_auto_save_timer() noexcept {
    MainWindow* active_mw = main_window_ ? main_window_.get() : registered_main_window_;
    if (active_mw != nullptr) {
        active_mw->cancel_temp_auto_save_timer();
    }
}

void AppCoordinator::hydrate_session_notes(const core::SessionSnapshot& snapshot,
                                           std::vector<std::string>* warnings_out,
                                           bool persist_default_note) {
    close_all_popouts();
    pending_temp_saves_.clear();
    cancel_temp_auto_save_timer();
    full_temp_flush_needed_ = true;
    popouts_cached_for_quit_ = false;
    quit_manifest_saved_ = false;
    cached_popout_states_.clear();
    loaded_main_window_state_ = snapshot.main_window;
    const int restored_font_dip =
        core::normalize_viewer_font_size_dip(snapshot.viewer_font_size_dip);
    font_loader_.set_base_body_font_dip(static_cast<float>(restored_font_dip));

    std::vector<core::NoteRecord> restored_notes;
    restored_notes.reserve(snapshot.temp_notes.size() + snapshot.opened_notes.size());

    std::unordered_set<core::NoteId> seen_ids;
    for (const core::NoteRecord& temp : snapshot.temp_notes) {
        if (temp.id == core::kInvalidNoteId) {
            push_warning(warnings_out, "Skipped invalid temporary note ID in session.");
            continue;
        }
        if (!core::is_valid_utf8(temp.body) || !core::is_valid_utf8(temp.title)) {
            push_warning(warnings_out, "Pruned temporary note with invalid UTF-8 in session.");
            continue;
        }
        if (!seen_ids.insert(temp.id).second) {
            push_warning(warnings_out, "Skipped duplicate temporary note ID in session.");
            continue;
        }
        restored_notes.push_back(temp);
    }

    std::unordered_set<std::string> seen_canonical_keys;
    for (const core::OpenedNoteEntry& entry : snapshot.opened_notes) {
        if (entry.id == core::kInvalidNoteId || seen_ids.find(entry.id) != seen_ids.end()) {
            push_warning(warnings_out, "Skipped duplicate or invalid opened note ID in session.");
            continue;
        }
        if (!core::is_valid_utf8(entry.display_path)) {
            push_warning(warnings_out, "Skipped opened note with invalid UTF-8 display path.");
            continue;
        }
        const std::string_view clean_display = strip_leading_utf8_boms(entry.display_path);
        if (clean_display.size() != entry.display_path.size()) {
            push_warning(warnings_out, "Stripped leading UTF-8 BOM from opened note display path.");
        }
        if (core::is_blank_utf8(clean_display)) {
            push_warning(warnings_out, "Skipped opened note with blank display path.");
            continue;
        }

        const auto wide_path = platform::utf8_to_wide(clean_display);
        if (!wide_path.has_value() || wide_path->empty()) {
            push_warning(warnings_out, "Skipped opened note with non-convertible path: " +
                                           std::string(clean_display));
            continue;
        }

        const platform::FileReadResult read_res = platform::read_file_bytes_detailed(*wide_path);
        core::NoteRecord rec{};
        rec.id = entry.id;
        rec.kind = core::NoteKind::Opened;
        rec.display_path.assign(clean_display);
        rec.display_alias = entry.display_alias;
        rec.lock_mode = entry.lock_mode;
        rec.title = core::extract_filename_utf8(clean_display);
        if (rec.title.empty()) {
            rec.title.assign(clean_display);
        }

        if (read_res.status == platform::FileReadStatus::Ok) {
            if (!core::is_valid_utf8(read_res.bytes)) {
                push_warning(warnings_out,
                             "Pruned non-UTF-8 opened note on restore: " + rec.display_path);
                continue;
            }
            rec.canonical_key = resolve_canonical_key_for_path(rec.display_path, *wide_path);
            if (rec.canonical_key.empty() || !seen_canonical_keys.insert(rec.canonical_key).second) {
                push_warning(warnings_out,
                             "Deduplicated colliding opened note path: " + rec.display_path);
                continue;
            }
            const core::BomSplitResult bom = core::split_utf8_bom(read_res.bytes);
            rec.has_utf8_bom = bom.has_bom;
            rec.body.assign(bom.body);
            rec.line_ending = core::detect_line_ending(rec.body);
            rec.sync = core::SyncFlags{};
        } else if (read_res.status == platform::FileReadStatus::NotFound) {
            rec.canonical_key = core::canonicalize_windows_path_key_utf8(rec.display_path);
            if (rec.canonical_key.empty() || !seen_canonical_keys.insert(rec.canonical_key).second) {
                push_warning(warnings_out,
                             "Deduplicated missing opened note path: " + rec.display_path);
                continue;
            }
            rec.body.clear();
            rec.has_utf8_bom = false;
            rec.line_ending = core::LineEnding::Crlf;
            rec.sync = core::SyncFlags{false, true, false};
        } else if (read_res.status == platform::FileReadStatus::InvalidPath) {
            push_warning(warnings_out,
                         "Pruned invalid opened note path on restore: " + rec.display_path);
            continue;
        } else {
            // Transient or fatal I/O error (e.g. offline network share): keep visible as missing.
            rec.canonical_key = core::canonicalize_windows_path_key_utf8(rec.display_path);
            if (rec.canonical_key.empty() || !seen_canonical_keys.insert(rec.canonical_key).second) {
                push_warning(warnings_out,
                             "Deduplicated inaccessible opened note path: " + rec.display_path);
                continue;
            }
            rec.sync = core::SyncFlags{false, true, false};
            push_warning(warnings_out,
                         "Opened note currently unreadable (marked missing): " + rec.display_path);
        }

        seen_ids.insert(rec.id);
        restored_notes.push_back(std::move(rec));
    }

    store_.restore_session(snapshot.next_note_id, std::move(restored_notes));

    if (store_.notes().empty()) {
        const core::NoteId def_id = store_.create_first_launch_default();
        if (persist_default_note) {
            if (const core::NoteRecord* def_rec = store_.find(def_id);
                def_rec != nullptr && has_valid_session_io(services_.session_io)) {
                (void)core::save_temp_note(services_.session_io, *def_rec);
            }
        }
    }

    active_note_id_ = (store_.find(snapshot.active_note_id) != nullptr)
                          ? snapshot.active_note_id
                          : core::kInvalidNoteId;
    ensure_valid_active_note();

    pending_popout_states_.clear();
    std::unordered_set<core::NoteId> seen_popout_ids;
    for (const core::PopOutWindowState& p : snapshot.popouts) {
        if (p.note_id != core::kInvalidNoteId && store_.find(p.note_id) != nullptr &&
            seen_popout_ids.insert(p.note_id).second) {
            pending_popout_states_.push_back(p);
        }
    }

    sync_file_watcher();

    MainWindow* active_mw = main_window_ ? main_window_.get() : registered_main_window_;
    if (active_mw != nullptr && active_mw->hwnd() != nullptr) {
        active_mw->refresh_viewer_typography();
    }
}

core::SessionLoadResult AppCoordinator::load_and_hydrate_session(
    std::vector<std::string>* warnings_out) {
    pending_manifest_backup_ = false;
    pending_manifest_backup_bytes_.reset();
    full_temp_flush_needed_ = false;

    if (!has_valid_session_io(services_.session_io)) {
        core::SessionLoadResult res{};
        res.status = core::SessionLoadStatus::IoError;
        full_temp_flush_needed_ = true;
        if (store_.notes().empty()) {
            (void)store_.create_first_launch_default();
            ensure_valid_active_note();
        }
        return res;
    }

    core::SessionLoadResult res = core::load_session(services_.session_io);
    if (warnings_out != nullptr) {
        for (const std::string& w : res.warnings) {
            warnings_out->push_back(w);
        }
    }

    if (res.status == core::SessionLoadStatus::Ok) {
        hydrate_session_notes(res.snapshot, warnings_out, true);
        full_temp_flush_needed_ = false;
    } else if (res.status == core::SessionLoadStatus::NotFound) {
        core::SessionSnapshot empty_snap{};
        hydrate_session_notes(empty_snap, warnings_out, true);
        full_temp_flush_needed_ = true;
        (void)save_session_manifest();
    } else {
        // UnsupportedVersion / Corrupt / IoError: do NOT clobber existing session.ini or temp/1.md.
        if (res.status == core::SessionLoadStatus::Corrupt ||
            res.status == core::SessionLoadStatus::UnsupportedVersion) {
            pending_manifest_backup_bytes_ =
                services_.session_io.read_bytes(core::kSessionManifestRelPath);
            pending_manifest_backup_ = pending_manifest_backup_bytes_.has_value();
        }
        full_temp_flush_needed_ = true;
        core::SessionSnapshot empty_snap{};
        hydrate_session_notes(empty_snap, warnings_out, false);
    }
    return res;
}

void AppCoordinator::cache_main_window_state(core::MainWindowState state) noexcept {
    loaded_main_window_state_ = state;
}

core::SessionSnapshot AppCoordinator::build_session_snapshot_impl(bool include_temp_bodies) const {
    core::SessionSnapshot snap{};
    snap.format_version = core::kSessionFormatVersion;
    snap.next_note_id = store_.next_note_id();
    snap.active_note_id = active_note_id_;
    snap.viewer_font_size_dip = viewer_font_size_dip();

    for (const core::NoteRecord& rec : store_.notes()) {
        if (rec.kind == core::NoteKind::Temporary) {
            if (include_temp_bodies) {
                snap.temp_notes.push_back(rec);
            } else {
                core::NoteRecord meta{};
                meta.id = rec.id;
                meta.kind = rec.kind;
                meta.title = rec.title;
                meta.lock_mode = rec.lock_mode;
                snap.temp_notes.push_back(std::move(meta));
            }
        } else {
            snap.opened_notes.push_back(core::OpenedNoteEntry{
                rec.id, rec.display_path, rec.display_alias, rec.lock_mode});
        }
    }

    MainWindow* active_mw = main_window_ ? main_window_.get() : registered_main_window_;
    if (active_mw != nullptr && active_mw->hwnd() != nullptr) {
        snap.main_window = active_mw->capture_window_state();
    } else {
        snap.main_window = loaded_main_window_state_;
    }

    if (popouts_cached_for_quit_) {
        for (const core::PopOutWindowState& p : cached_popout_states_) {
            if (store_.find(p.note_id) != nullptr) {
                snap.popouts.push_back(p);
            }
        }
    } else {
        snap.popouts = collect_live_popout_states();
    }
    return snap;
}

core::SessionSnapshot AppCoordinator::build_session_snapshot() const {
    return build_session_snapshot_impl(true);
}

core::SessionSaveResult AppCoordinator::save_session_manifest() {
    if (!has_valid_session_io(services_.session_io)) {
        return core::SessionSaveResult{false, core::SessionSaveError::MissingCallback,
                                       "SessionIO unavailable"};
    }
    if (pending_manifest_backup_) {
        if (pending_manifest_backup_bytes_.has_value()) {
            if (!services_.session_io.write_atomic(kSessionManifestBackupRelPath,
                                                   *pending_manifest_backup_bytes_)) {
                return core::SessionSaveResult{false, core::SessionSaveError::IoFailed,
                                               "Failed to back up session manifest"};
            }
        }
        pending_manifest_backup_ = false;
        pending_manifest_backup_bytes_.reset();
    }
    const core::SessionSnapshot snap = build_session_snapshot_impl(true);
    const core::SessionSaveResult res = core::save_session(services_.session_io, snap);
    if (res.ok) {
        full_temp_flush_needed_ = false;
        last_saved_main_bounds_ = snap.main_window.bounds;
        pending_temp_saves_.clear();
        cancel_temp_auto_save_timer();
    }
    if (popouts_cached_for_quit_ && res.ok) {
        quit_manifest_saved_ = true;
    }
    return res;
}

core::SessionSaveResult AppCoordinator::save_manifest_only() {
    if (!has_valid_session_io(services_.session_io)) {
        return core::SessionSaveResult{false, core::SessionSaveError::MissingCallback,
                                       "SessionIO unavailable"};
    }
    if (pending_manifest_backup_ || full_temp_flush_needed_) {
        return save_session_manifest();
    }
    if (!pending_temp_saves_.empty() && !flush_pending_temp_saves()) {
        return core::SessionSaveResult{false, core::SessionSaveError::IoFailed,
                                       "Failed to flush pending temporary note files"};
    }
    const core::SessionSnapshot snap = build_session_snapshot_impl(false);
    const std::string manifest = core::serialize_manifest(snap);
    if (!services_.session_io.write_atomic(core::kSessionManifestRelPath, manifest)) {
        return core::SessionSaveResult{false, core::SessionSaveError::IoFailed,
                                       "Failed to write session manifest"};
    }
    last_saved_main_bounds_ = snap.main_window.bounds;
    if (popouts_cached_for_quit_) {
        quit_manifest_saved_ = true;
    }
    return core::SessionSaveResult{true, core::SessionSaveError::None, {}};
}

core::NoteId AppCoordinator::create_temporary_note() {
    const core::NoteId id = store_.create_temporary_note();
    if (id == core::kInvalidNoteId) {
        return core::kInvalidNoteId;
    }
    active_note_id_ = id;
    pending_temp_saves_.insert(id);
    if (!save_manifest_only().ok) {
        (void)flush_pending_temp_saves();
    }
    return id;
}

bool AppCoordinator::rename_temporary_note(core::NoteId id, std::string_view new_title) {
    if (!store_.rename_temporary_note(id, new_title)) {
        return false;
    }
    (void)save_manifest_only();
    return true;
}

bool AppCoordinator::delete_temporary_note(core::NoteId id) {
    const core::NoteId prev_active = active_note_id_;
    if (active_note_id_ == id) {
        active_note_id_ = find_fallback_note_id(store_, id);
    }
    {
        ScopedSuppressManifestSave suppress(suppress_popout_manifest_save_depth_);
        if (!store_.delete_temporary_note(id)) {
            active_note_id_ = prev_active;
            return false;
        }
        pending_temp_saves_.erase(id);
        if (pending_temp_saves_.empty()) {
            cancel_temp_auto_save_timer();
        }
        (void)close_popout_for_note(id);
    }
    ensure_valid_active_note();
    if (!pending_manifest_backup_ && has_valid_session_io(services_.session_io)) {
        (void)core::delete_temp_note_file(services_.session_io, id);
    }
    const core::SessionSaveResult save_res = save_manifest_only();
    if (!save_res.ok) {
        (void)flush_pending_temp_saves();
    }
    return true;
}

OpenFileOutcome AppCoordinator::open_file_from_wide_path(std::wstring_view abs_path_wide) {
    if (abs_path_wide.empty()) {
        return OpenFileOutcome{OpenFileStatus::InvalidPath, core::kInvalidNoteId, "Empty path"};
    }
    const auto utf8 = platform::wide_to_utf8(abs_path_wide);
    if (!utf8.has_value() || utf8->empty()) {
        return OpenFileOutcome{OpenFileStatus::InvalidPath, core::kInvalidNoteId,
                               "Invalid UTF-16 path"};
    }
    return open_file_from_path(*utf8);
}

OpenFileOutcome AppCoordinator::open_file_from_path(std::string_view abs_path_utf8) {
    if (core::is_blank_utf8(abs_path_utf8) || !core::is_valid_utf8(abs_path_utf8)) {
        return OpenFileOutcome{OpenFileStatus::InvalidPath, core::kInvalidNoteId,
                               "Invalid UTF-8 path"};
    }
    const auto wide_path = platform::utf8_to_wide(abs_path_utf8);
    if (!wide_path.has_value() || wide_path->empty()) {
        return OpenFileOutcome{OpenFileStatus::InvalidPath, core::kInvalidNoteId,
                               "Path conversion failed"};
    }

    const platform::FileReadResult read_res = platform::read_file_bytes_detailed(*wide_path);
    if (read_res.status == platform::FileReadStatus::NotFound) {
        return OpenFileOutcome{OpenFileStatus::NotFound, core::kInvalidNoteId, "File not found"};
    }
    if (read_res.status == platform::FileReadStatus::InvalidPath) {
        return OpenFileOutcome{OpenFileStatus::InvalidPath, core::kInvalidNoteId, "Invalid path"};
    }
    if (read_res.status != platform::FileReadStatus::Ok) {
        return OpenFileOutcome{OpenFileStatus::ReadError, core::kInvalidNoteId,
                               "Unable to read file"};
    }
    if (!core::is_valid_utf8(read_res.bytes)) {
        return OpenFileOutcome{OpenFileStatus::InvalidUtf8, core::kInvalidNoteId,
                               "File is not valid UTF-8"};
    }

    const std::string canonical_key = resolve_canonical_key_for_path(abs_path_utf8, *wide_path);
    const core::OpenNoteResult open_res =
        store_.open_note(abs_path_utf8, canonical_key, read_res.bytes);
    if (!open_res.ok) {
        return OpenFileOutcome{OpenFileStatus::ReadError, core::kInvalidNoteId,
                               "NoteStore rejected opened file"};
    }

    if (!open_res.already_open) {
        active_note_id_ = open_res.note_id;
        sync_file_watcher();
        if (!save_manifest_only().ok) {
            (void)flush_pending_temp_saves();
        }
        return OpenFileOutcome{OpenFileStatus::Ok, open_res.note_id, {}};
    }
    const core::NoteId prev_active = active_note_id_;
    set_active_note_id(open_res.note_id);
    if (open_res.note_id != prev_active) {
        (void)save_manifest_only();
    }
    return OpenFileOutcome{OpenFileStatus::AlreadyOpen, open_res.note_id, {}};
}

bool AppCoordinator::close_opened_note(core::NoteId id) {
    const core::NoteId prev_active = active_note_id_;
    if (active_note_id_ == id) {
        active_note_id_ = find_fallback_note_id(store_, id);
    }
    {
        ScopedSuppressManifestSave suppress(suppress_popout_manifest_save_depth_);
        if (!store_.close_opened_note(id)) {
            active_note_id_ = prev_active;
            return false;
        }
        (void)close_popout_for_note(id);
    }
    ensure_valid_active_note();
    sync_file_watcher();
    if (!save_manifest_only().ok) {
        (void)flush_pending_temp_saves();
    }
    return true;
}

bool AppCoordinator::set_note_lock_mode(core::NoteId id, core::NoteLockMode mode) {
    if (!core::is_valid_lock_mode(mode)) {
        return false;
    }
    const core::NoteRecord* rec = store_.find(id);
    if (rec == nullptr) {
        return false;
    }
    const bool changed = (rec->lock_mode != mode);
    if (rec->kind == core::NoteKind::Temporary && mode != core::NoteLockMode::Unlocked &&
        pending_temp_saves_.find(id) != pending_temp_saves_.end()) {
        (void)flush_pending_temp_saves();
    }
    if (!store_.set_lock_mode(id, mode)) {
        return false;
    }
    if (changed) {
        (void)save_manifest_only();
    }
    return true;
}

bool AppCoordinator::set_note_display_alias(core::NoteId id, std::string_view raw_alias) {
    const core::NoteRecord* rec = store_.find(id);
    if (rec == nullptr || rec->kind != core::NoteKind::Opened) {
        return false;
    }
    const std::string prev_alias = rec->display_alias;
    if (!store_.set_display_alias(id, raw_alias)) {
        return false;
    }
    const core::NoteRecord* updated = store_.find(id);
    if (updated != nullptr && updated->display_alias != prev_alias) {
        (void)save_manifest_only();
    }
    return true;
}

std::uint64_t AppCoordinator::edit_note_body(core::NoteId id, std::string restored_utf8_body) {
    if (!store_.update_body(id, restored_utf8_body)) {
        return 0;
    }
    const core::NoteRecord* rec = store_.find(id);
    if (rec == nullptr) {
        return 0;
    }
    if (rec->kind == core::NoteKind::Temporary) {
        pending_temp_saves_.insert(id);
        if (!pending_manifest_backup_) {
            schedule_temp_auto_save_timer();
        }
    }
    return rec->content_revision;
}

bool AppCoordinator::flush_pending_temp_saves() {
    if (pending_temp_saves_.empty()) {
        cancel_temp_auto_save_timer();
        return true;
    }
    if (pending_manifest_backup_) {
        // Do not overwrite pre-existing temp/*.md before save_session_manifest()
        // commits the one-shot session.ini.bak backup.
        cancel_temp_auto_save_timer();
        return false;
    }

    std::vector<core::NoteId> ids(pending_temp_saves_.begin(), pending_temp_saves_.end());
    std::sort(ids.begin(), ids.end());

    const bool has_io = has_valid_session_io(services_.session_io);
    bool all_ok = true;
    for (core::NoteId id : ids) {
        const core::NoteRecord* rec = store_.find(id);
        if (rec == nullptr || rec->kind != core::NoteKind::Temporary) {
            pending_temp_saves_.erase(id);
            continue;
        }
        if (!has_io) {
            all_ok = false;
            continue;
        }
        const core::SessionSaveResult res = core::save_temp_note(services_.session_io, *rec);
        if (res.ok) {
            pending_temp_saves_.erase(id);
        } else {
            all_ok = false;
        }
    }

    if (pending_temp_saves_.empty()) {
        cancel_temp_auto_save_timer();
    }
    return all_ok;
}

core::CheckboxToggleResult AppCoordinator::toggle_checkbox(core::NoteId id,
                                                           std::uint64_t expected_rev,
                                                           std::size_t mark_offset) {
    const core::CheckboxToggleResult res = store_.toggle_checkbox(id, expected_rev, mark_offset);
    if (!res.patched) {
        return res;
    }

    const core::NoteRecord* rec = store_.find(id);
    if (rec == nullptr) {
        return res;
    }

    if (res.action == core::CheckboxWriteAction::PersistTempNote) {
        if (!pending_manifest_backup_ && has_valid_session_io(services_.session_io) &&
            core::save_temp_note(services_.session_io, *rec).ok) {
            pending_temp_saves_.erase(id);
            if (pending_temp_saves_.empty()) {
                cancel_temp_auto_save_timer();
            }
        } else {
            pending_temp_saves_.insert(id);
            if (!pending_manifest_backup_) {
                schedule_temp_auto_save_timer();
            }
        }
    } else if (res.action == core::CheckboxWriteAction::WriteOpenedNoteToDisk) {
        const auto wide_path = platform::utf8_to_wide(rec->display_path);
        const std::string wire_bytes = core::join_utf8_bom(rec->body, rec->has_utf8_bom);
        const std::uint64_t hash = core::fnv1a_64(wire_bytes);
        const std::string key = rec->canonical_key;
        self_write_tracker_.record_self_write(key, hash, current_time_ms());

        const bool wrote = wide_path.has_value() && !wide_path->empty() &&
                           platform::write_file_atomic(*wide_path, wire_bytes);
        if (!wrote) {
            self_write_tracker_.clear(key);
            core::SyncFlags fallback = rec->sync;
            fallback.dirty = true;
            (void)store_.set_sync_flags(id, fallback);
        }
    }
    return res;
}

SaveNoteOutcome AppCoordinator::save_note(core::NoteId id) {
    const core::NoteRecord* rec = store_.find(id);
    if (rec == nullptr) {
        return SaveNoteOutcome{SaveNoteStatus::InvalidNote, "Note not found"};
    }
    if (rec->kind == core::NoteKind::Temporary) {
        return SaveNoteOutcome{SaveNoteStatus::NeedsSaveAs, "Temporary note requires Save As"};
    }
    if (rec->lock_mode == core::NoteLockMode::ReadOnly) {
        return SaveNoteOutcome{SaveNoteStatus::ReadOnly, "Note is locked to Read-Only"};
    }

    const auto wide_path = platform::utf8_to_wide(rec->display_path);
    if (!wide_path.has_value() || wide_path->empty() || !parent_directory_exists(*wide_path)) {
        return SaveNoteOutcome{SaveNoteStatus::NeedsSaveAs, "Parent directory no longer exists"};
    }

    const std::string wire_bytes = core::join_utf8_bom(rec->body, rec->has_utf8_bom);
    const std::uint64_t hash = core::fnv1a_64(wire_bytes);
    const std::string key = rec->canonical_key;
    const bool was_missing = rec->sync.missing;

    self_write_tracker_.record_self_write(key, hash, current_time_ms());
    if (!platform::write_file_atomic(*wide_path, wire_bytes)) {
        self_write_tracker_.clear(key);
        return SaveNoteOutcome{SaveNoteStatus::WriteFailed, "Atomic write failed"};
    }

    (void)store_.mark_saved(id);
    if (was_missing) {
        sync_file_watcher();
    }
    return SaveNoteOutcome{SaveNoteStatus::Saved, {}};
}

std::optional<core::NoteId> AppCoordinator::preview_save_as_collision(
    core::NoteId source_id, std::string_view dest_abs_path_utf8) const {
    if (core::is_blank_utf8(dest_abs_path_utf8) || !core::is_valid_utf8(dest_abs_path_utf8)) {
        return std::nullopt;
    }
    const auto wide_path = platform::utf8_to_wide(dest_abs_path_utf8);
    const std::string key = resolve_canonical_key_for_path(
        dest_abs_path_utf8, wide_path.has_value() ? std::wstring_view(*wide_path) : std::wstring_view{});
    if (key.empty()) {
        return std::nullopt;
    }
    return store_.preview_save_as_collision(source_id, key);
}

SaveAsOutcome AppCoordinator::save_note_as(core::NoteId id, std::string_view dest_abs_path_utf8) {
    const core::NoteRecord* rec = store_.find(id);
    if (rec == nullptr) {
        return SaveAsOutcome{false, {}, "Note not found"};
    }
    if (core::is_blank_utf8(dest_abs_path_utf8) || !core::is_valid_utf8(dest_abs_path_utf8)) {
        return SaveAsOutcome{false, {}, "Invalid destination path"};
    }

    const auto wide_path = platform::utf8_to_wide(dest_abs_path_utf8);
    if (!wide_path.has_value() || wide_path->empty() || !parent_directory_exists(*wide_path)) {
        return SaveAsOutcome{false, {}, "Destination directory does not exist"};
    }

    // Refuse overwriting any Read-Only Opened Note (colliding peer or self-overwrite) BEFORE disk I/O.
    const std::string pre_dest_key = resolve_canonical_key_for_path(dest_abs_path_utf8, *wide_path);
    if (!pre_dest_key.empty()) {
        if (const auto pre_collision = store_.preview_save_as_collision(id, pre_dest_key);
            pre_collision.has_value()) {
            const core::NoteRecord* colliding = store_.find(*pre_collision);
            if (colliding != nullptr && colliding->lock_mode == core::NoteLockMode::ReadOnly) {
                return SaveAsOutcome{false, {}, "Destination note is locked to Read-Only"};
            }
        }
        if (rec->kind == core::NoteKind::Opened && rec->lock_mode == core::NoteLockMode::ReadOnly &&
            pre_dest_key == rec->canonical_key) {
            return SaveAsOutcome{false, {}, "Destination note is locked to Read-Only"};
        }
    }

    const std::string wire_bytes = core::join_utf8_bom(rec->body, rec->has_utf8_bom);
    const std::uint64_t hash = core::fnv1a_64(wire_bytes);
    const std::string lexical_key = core::canonicalize_windows_path_key_utf8(dest_abs_path_utf8);
    const std::uint64_t ts = current_time_ms();
    self_write_tracker_.record_self_write(lexical_key, hash, ts);

    if (!platform::write_file_atomic(*wide_path, wire_bytes)) {
        self_write_tracker_.clear(lexical_key);
        return SaveAsOutcome{false, {}, "Atomic write failed"};
    }

    const std::string resolved_key = resolve_canonical_key_for_path(dest_abs_path_utf8, *wide_path);
    if (resolved_key != lexical_key) {
        self_write_tracker_.record_self_write(resolved_key, hash, ts);
    }

    const core::NoteId prev_active = active_note_id_;
    const auto collision_id = store_.preview_save_as_collision(id, resolved_key);
    if (collision_id.has_value() && active_note_id_ == *collision_id) {
        active_note_id_ = id;
    }

    core::SaveAsCommitResult commit{};
    {
        ScopedSuppressManifestSave suppress(suppress_popout_manifest_save_depth_);
        commit = store_.commit_save_as(id, dest_abs_path_utf8, resolved_key);
        if (!commit.ok) {
            active_note_id_ = prev_active;
            return SaveAsOutcome{false, commit, "NoteStore commit_save_as failed"};
        }

        pending_temp_saves_.erase(id);
        if (commit.obsolete_temp_file_id != core::kInvalidNoteId) {
            pending_temp_saves_.erase(commit.obsolete_temp_file_id);
        }
        if (pending_temp_saves_.empty()) {
            cancel_temp_auto_save_timer();
        }
        if (commit.evicted_id != core::kInvalidNoteId) {
            (void)close_popout_for_note(commit.evicted_id);
        }
    }
    if (active_note_id_ == commit.evicted_id) {
        active_note_id_ = commit.surviving_id;
    }
    ensure_valid_active_note();

    sync_file_watcher();
    if (!pending_manifest_backup_ && commit.obsolete_temp_file_id != core::kInvalidNoteId &&
        has_valid_session_io(services_.session_io)) {
        (void)core::delete_temp_note_file(services_.session_io, commit.obsolete_temp_file_id);
    }
    (void)save_manifest_only();
    return SaveAsOutcome{true, commit, {}};
}

bool AppCoordinator::reload_note_from_disk(core::NoteId id) {
    const core::NoteRecord* rec = store_.find(id);
    if (rec == nullptr || rec->kind != core::NoteKind::Opened) {
        return false;
    }
    const auto wide_path = platform::utf8_to_wide(rec->display_path);
    if (!wide_path.has_value() || wide_path->empty()) {
        return false;
    }

    const platform::FileReadResult read_res = platform::read_file_bytes_detailed(*wide_path);
    if (read_res.status == platform::FileReadStatus::NotFound) {
        (void)store_.set_sync_flags(id, core::SyncFlags{rec->sync.dirty, true, false});
        return false;
    }
    if (read_res.status != platform::FileReadStatus::Ok || !core::is_valid_utf8(read_res.bytes)) {
        return false;
    }
    return store_.apply_external_reload(id, read_res.bytes);
}

bool AppCoordinator::keep_local_edits(core::NoteId id) {
    const core::NoteRecord* rec = store_.find(id);
    if (rec == nullptr || rec->kind != core::NoteKind::Opened) {
        return false;
    }
    core::SyncFlags next = rec->sync;
    next.external_change_pending = false;
    return store_.set_sync_flags(id, next);
}

bool AppCoordinator::open_hyperlink(std::string_view href) const {
    return services_.open_hyperlink ? services_.open_hyperlink(href) : false;
}

void AppCoordinator::sync_file_watcher() {
    if (!services_.enable_file_watcher && !file_watcher_.is_running()) {
        return;
    }
    std::vector<platform::WatchedFileEntry> entries;
    for (const core::NoteRecord& rec : store_.notes()) {
        if (rec.kind != core::NoteKind::Opened) {
            continue;
        }
        const auto wide_path = platform::utf8_to_wide(rec.display_path);
        if (!wide_path.has_value() || wide_path->empty()) {
            continue;
        }
        entries.push_back(platform::WatchedFileEntry{rec.canonical_key, *wide_path});
    }
    file_watcher_.set_watched_files(std::move(entries));
}

WatcherProcessResult AppCoordinator::process_file_watcher_events(std::uint64_t now_ms) {
    std::vector<std::string> dirty_keys = file_watcher_.drain_dirty_keys();
    if (!pending_retry_keys_.empty()) {
        std::unordered_set<std::string> seen(dirty_keys.begin(), dirty_keys.end());
        for (const std::string& retry_key : pending_retry_keys_) {
            if (seen.insert(retry_key).second) {
                dirty_keys.push_back(retry_key);
            }
        }
        pending_retry_keys_.clear();
    }
    return process_dirty_keys(dirty_keys, now_ms);
}

WatcherProcessResult AppCoordinator::process_dirty_keys(std::span<const std::string> dirty_keys,
                                                        std::uint64_t now_ms) {
    WatcherProcessResult result{};
    for (const std::string& key : dirty_keys) {
        const core::NoteRecord* rec = store_.find_by_canonical_key(key);
        if (rec == nullptr || rec->kind != core::NoteKind::Opened) {
            pending_retry_keys_.erase(key);
            continue;
        }
        const core::NoteId note_id = rec->id;
        const std::string canonical_key = rec->canonical_key;
        const core::SyncFlags current_flags = rec->sync;
        const auto wide_path = platform::utf8_to_wide(rec->display_path);
        if (!wide_path.has_value() || wide_path->empty()) {
            pending_retry_keys_.erase(canonical_key);
            continue;
        }

        const platform::FileProbeResult probe = platform::probe_file_and_evaluate(
            canonical_key, *wide_path, current_flags, self_write_tracker_, now_ms);
        ++result.processed_count;

        if (probe.status == platform::FileProbeStatus::RetryLater) {
            pending_retry_keys_.insert(canonical_key);
            result.needs_retry = true;
            continue;
        }

        pending_retry_keys_.erase(canonical_key);
        switch (probe.decision.action) {
            case core::SyncAction::Ignore:
                break;
            case core::SyncAction::AutoReload:
            case core::SyncAction::ClearMissingAndAutoReload:
                if (probe.raw_bytes.has_value() && core::is_valid_utf8(*probe.raw_bytes)) {
                    (void)store_.apply_external_reload(note_id, *probe.raw_bytes);
                }
                break;
            case core::SyncAction::SetExternalChangePending:
            case core::SyncAction::MarkMissing:
            case core::SyncAction::ClearMissingAndSetConflict:
                (void)store_.set_sync_flags(note_id, probe.decision.next_flags);
                break;
        }
    }
    return result;
}

bool AppCoordinator::is_run_on_startup_enabled() const {
    return services_.is_startup_enabled ? services_.is_startup_enabled() : false;
}

bool AppCoordinator::toggle_run_on_startup(HWND parent_hwnd) {
    const bool currently_enabled = is_run_on_startup_enabled();
    const std::wstring exe_path = services_.get_exe_path ? services_.get_exe_path() : std::wstring{};
    const bool ok = services_.set_startup_enabled
                        ? services_.set_startup_enabled(!currently_enabled, exe_path)
                        : false;
    if (!ok) {
        notify_user_message(parent_hwnd, kDefaultStartupPolicyBlockedTitle,
                            kDefaultStartupPolicyBlockedMessage, MB_OK | MB_ICONWARNING);
        return false;
    }
    return true;
}

int AppCoordinator::viewer_font_size_dip() const noexcept {
    const float raw = font_loader_.base_body_font_dip();
    const int rounded = std::isfinite(raw) ? static_cast<int>(std::lround(raw))
                                           : core::kDefaultViewerFontSizeDip;
    return core::normalize_viewer_font_size_dip(rounded);
}

bool AppCoordinator::set_viewer_font_size_dip(int dip) {
    const int normalized = core::normalize_viewer_font_size_dip(dip);
    const int current = viewer_font_size_dip();
    const float raw_before = font_loader_.base_body_font_dip();
    if (normalized == current &&
        std::fabs(raw_before - static_cast<float>(normalized)) < 0.01f) {
        return false;
    }
    font_loader_.set_base_body_font_dip(static_cast<float>(normalized));
    (void)save_manifest_only();

    MainWindow* active_mw = main_window_ ? main_window_.get() : registered_main_window_;
    if (active_mw != nullptr && active_mw->hwnd() != nullptr) {
        active_mw->refresh_viewer_typography();
    }
    for (const auto& [id, ptr] : popouts_) {
        if (ptr && ptr->hwnd() != nullptr) {
            ptr->refresh_viewer_typography();
        }
    }
    return true;
}

bool AppCoordinator::step_viewer_font_size(int delta) {
    return set_viewer_font_size_dip(
        core::step_viewer_font_size_dip(viewer_font_size_dip(), delta));
}

void AppCoordinator::erase_pending_popout_state(core::NoteId id) noexcept {
    pending_popout_states_.erase(
        std::remove_if(pending_popout_states_.begin(), pending_popout_states_.end(),
                       [id](const core::PopOutWindowState& s) { return s.note_id == id; }),
        pending_popout_states_.end());
}

void AppCoordinator::erase_popout_order(core::NoteId id) noexcept {
    popout_order_.erase(std::remove(popout_order_.begin(), popout_order_.end(), id),
                        popout_order_.end());
}

std::vector<core::PopOutWindowState> AppCoordinator::collect_live_popout_states() const {
    std::vector<core::PopOutWindowState> states;
    std::unordered_set<core::NoteId> seen;
    states.reserve(popout_order_.size() + pending_popout_states_.size());

    for (core::NoteId id : popout_order_) {
        const auto it = popouts_.find(id);
        if (it == popouts_.end() || !it->second || it->second->hwnd() == nullptr) {
            continue;
        }
        if (store_.find(id) == nullptr || !seen.insert(id).second) {
            continue;
        }
        states.push_back(it->second->capture_window_state());
    }

    for (const core::PopOutWindowState& p : pending_popout_states_) {
        if (p.note_id == core::kInvalidNoteId || store_.find(p.note_id) == nullptr) {
            continue;
        }
        if (seen.insert(p.note_id).second) {
            states.push_back(p);
        }
    }
    return states;
}

PopOutWindow* AppCoordinator::open_or_focus_popout(core::NoteId id,
                                                   const core::PopOutWindowState* initial_state,
                                                   bool show_window) {
    if (id == core::kInvalidNoteId || store_.find(id) == nullptr) {
        return nullptr;
    }
    if ((!d2d_factory_ || !dwrite_factory_) && !init_graphics()) {
        return nullptr;
    }

    reap_retired_popouts();

    if (const auto it = popouts_.find(id); it != popouts_.end()) {
        if (it->second && it->second->hwnd() != nullptr && ::IsWindow(it->second->hwnd()) != FALSE) {
            it->second->focus_existing();
            return it->second.get();
        }
        if (it->second) {
            retired_popouts_.push_back(std::move(it->second));
        }
        popouts_.erase(it);
        erase_popout_order(id);
        reap_retired_popouts();
    }

    auto popout = std::make_unique<PopOutWindow>(*this);
    const HINSTANCE inst = (instance_ != nullptr) ? instance_ : ::GetModuleHandleW(nullptr);
    if (!popout->create(inst, id, initial_state, show_window)) {
        return nullptr;
    }

    popouts_cached_for_quit_ = false;
    quit_manifest_saved_ = false;
    cached_popout_states_.clear();
    erase_pending_popout_state(id);

    PopOutWindow* raw = popout.get();
    popouts_.emplace(id, std::move(popout));
    popout_order_.push_back(id);

    if (suppress_popout_manifest_save_depth_ == 0) {
        (void)save_manifest_only();
    }
    return raw;
}

bool AppCoordinator::close_popout_for_note(core::NoteId id) {
    erase_pending_popout_state(id);
    cached_popout_states_.erase(
        std::remove_if(cached_popout_states_.begin(), cached_popout_states_.end(),
                       [id](const core::PopOutWindowState& s) { return s.note_id == id; }),
        cached_popout_states_.end());

    const auto it = popouts_.find(id);
    if (it == popouts_.end()) {
        reap_retired_popouts();
        return false;
    }

    std::unique_ptr<PopOutWindow> victim = std::move(it->second);
    popouts_.erase(it);
    erase_popout_order(id);

    if (victim) {
        PopOutWindow* raw = victim.get();
        retired_popouts_.push_back(std::move(victim));
        raw->destroy();
    }
    reap_retired_popouts();

    if (suppress_popout_manifest_save_depth_ == 0) {
        (void)save_manifest_only();
    }
    return true;
}

std::size_t AppCoordinator::restore_pending_popouts(HINSTANCE instance, bool show_windows) {
    if (instance != nullptr) {
        instance_ = instance;
    }

    std::vector<core::PopOutWindowState> to_restore = std::move(pending_popout_states_);
    pending_popout_states_.clear();
    popouts_cached_for_quit_ = false;
    quit_manifest_saved_ = false;
    cached_popout_states_.clear();

    ScopedSuppressManifestSave suppress(suppress_popout_manifest_save_depth_);
    std::unordered_set<core::NoteId> seen;
    std::size_t restored_count = 0;

    for (const core::PopOutWindowState& st : to_restore) {
        if (st.note_id == core::kInvalidNoteId || store_.find(st.note_id) == nullptr) {
            continue;
        }
        if (!seen.insert(st.note_id).second) {
            continue;
        }
        if (popouts_.find(st.note_id) != popouts_.end()) {
            continue;
        }
        if (open_or_focus_popout(st.note_id, &st, show_windows) != nullptr) {
            ++restored_count;
        }
    }
    return restored_count;
}

void AppCoordinator::prepare_for_quit() {
    (void)flush_pending_temp_saves();
    cached_popout_states_ = collect_live_popout_states();
    popouts_cached_for_quit_ = true;
    quit_manifest_saved_ = false;
    close_all_popouts();
}

void AppCoordinator::close_all_popouts() {
    ScopedSuppressManifestSave suppress(suppress_popout_manifest_save_depth_);
    std::vector<PopOutWindow*> to_destroy;
    to_destroy.reserve(popouts_.size());
    for (auto& [id, ptr] : popouts_) {
        if (ptr) {
            to_destroy.push_back(ptr.get());
            retired_popouts_.push_back(std::move(ptr));
        }
    }
    popouts_.clear();
    popout_order_.clear();

    for (PopOutWindow* raw : to_destroy) {
        raw->destroy();
    }
    reap_retired_popouts();
}

bool AppCoordinator::translate_shortcut_message(const MSG& msg) {
    if (msg.hwnd == nullptr || msg.message != WM_KEYDOWN) {
        return false;
    }
    HWND root = ::GetAncestor(msg.hwnd, GA_ROOT);
    if (root == nullptr) {
        root = msg.hwnd;
    }

    MainWindow* active_mw = main_window_ ? main_window_.get() : registered_main_window_;
    if (active_mw != nullptr && active_mw->hwnd() != nullptr && root == active_mw->hwnd()) {
        const bool handled = active_mw->translate_shortcut_message(msg);
        reap_retired_popouts();
        return handled;
    }

    for (const auto& [id, ptr] : popouts_) {
        if (ptr && ptr->hwnd() == root) {
            PopOutWindow* target = ptr.get();
            const bool handled = target->translate_shortcut_message(msg);
            reap_retired_popouts();
            return handled;
        }
    }
    return false;
}

void AppCoordinator::notify_popout_destroyed(core::NoteId id, PopOutWindow* popout) {
    const auto it = popouts_.find(id);
    if (it == popouts_.end() || it->second.get() != popout) {
        return;
    }

    // Transfer ownership to retired_popouts_ without deleting while wnd_proc is on the stack.
    retired_popouts_.push_back(std::move(it->second));
    popouts_.erase(it);
    erase_popout_order(id);

    if (suppress_popout_manifest_save_depth_ == 0) {
        (void)save_manifest_only();
    }
}

void AppCoordinator::reap_retired_popouts() noexcept {
    retired_popouts_.erase(
        std::remove_if(retired_popouts_.begin(), retired_popouts_.end(),
                       [](const std::unique_ptr<PopOutWindow>& p) {
                           return !p || !p->is_in_dispatch();
                       }),
        retired_popouts_.end());
}

void AppCoordinator::refresh_popout_watcher_banners() {
    for (const auto& [id, ptr] : popouts_) {
        if (ptr && ptr->hwnd() != nullptr) {
            ptr->refresh_watcher_banner();
        }
    }
}

PopOutWindow* AppCoordinator::find_popout(core::NoteId id) const noexcept {
    const auto it = popouts_.find(id);
    if (it == popouts_.end()) {
        return nullptr;
    }
    return it->second.get();
}

void AppCoordinator::register_main_window(MainWindow* win) noexcept {
    registered_main_window_ = win;
    if (win != nullptr && win->hwnd() != nullptr) {
        last_saved_main_bounds_ = win->capture_window_state().bounds;
    } else {
        last_saved_main_bounds_.reset();
    }
    if (win != nullptr && !pending_temp_saves_.empty() && !pending_manifest_backup_) {
        win->schedule_temp_auto_save_timer();
    }
}

void AppCoordinator::unregister_main_window(MainWindow* win) noexcept {
    if (registered_main_window_ == win) {
        registered_main_window_ = nullptr;
        last_saved_main_bounds_.reset();
    }
}

void AppCoordinator::set_active_note_id(core::NoteId id) {
    if (id == core::kInvalidNoteId || store_.find(id) != nullptr) {
        if (id != active_note_id_ && !pending_temp_saves_.empty()) {
            (void)flush_pending_temp_saves();
        }
        active_note_id_ = id;
    }
}

core::NoteId AppCoordinator::active_note_id() const noexcept {
    return active_note_id_;
}

std::uint64_t AppCoordinator::current_time_ms() const {
    return services_.now_ms ? services_.now_ms() : ::GetTickCount64();
}

void AppCoordinator::notify_user_message(HWND parent,
                                         std::wstring_view title,
                                         std::wstring_view message,
                                         UINT flags) const {
    if (services_.show_message_box) {
        services_.show_message_box(parent, title, message, flags);
    }
}

}  // namespace pin_notes::ui
