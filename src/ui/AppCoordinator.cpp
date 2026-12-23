#include "ui/AppCoordinator.hpp"

#include "core/TextUtils.hpp"
#include "platform/AppPaths.hpp"
#include "platform/StartupRegistry.hpp"
#include "platform/Utf8Win32.hpp"
#include "ui/MainWindow.hpp"
#include "ui/MarkdownRenderer.hpp"

#include <algorithm>
#include <unordered_set>
#include <utility>

namespace pin_notes::ui {

namespace {

void push_warning(std::vector<std::string>* out, std::string msg) {
    if (out != nullptr) {
        out->push_back(std::move(msg));
    }
}

bool has_valid_session_io(const core::SessionIO& io) noexcept {
    return static_cast<bool>(io.read_bytes) && static_cast<bool>(io.write_atomic) &&
           static_cast<bool>(io.remove);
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

AppCoordinator::AppCoordinator(CoordinatorServices services) : services_(std::move(services)) {
    if (!has_valid_session_io(services_.session_io)) {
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
        services_.open_hyperlink = [](std::string_view href) { return ui::open_hyperlink(href); };
    }
    if (!services_.now_ms) {
        services_.now_ms = []() -> std::uint64_t { return ::GetTickCount64(); };
    }
}

AppCoordinator::~AppCoordinator() noexcept {
    file_watcher_.stop();
    tray_controller_.shutdown();
    main_window_.reset();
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
    if (!init_graphics()) {
        return 1;
    }

    (void)load_and_hydrate_session();

    main_window_ = std::make_unique<MainWindow>(*this);
    const bool start_visible =
        loaded_main_window_state_.visible || !services_.enable_tray;
    if (!main_window_->create(instance, single_instance_wakeup_msg, start_visible, cmd_show)) {
        main_window_.reset();
        return 1;
    }

    if (services_.enable_file_watcher && main_window_->hwnd() != nullptr) {
        (void)file_watcher_.start(main_window_->hwnd(), platform::kDefaultFileWatcherNotifyMessage);
        sync_file_watcher();
        main_window_->refresh_watcher_banner();
    }

    MSG msg{};
    while (::GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (main_window_ && main_window_->translate_shortcut_message(msg)) {
            continue;
        }
        ::TranslateMessage(&msg);
        ::DispatchMessageW(&msg);
    }

    (void)save_session_manifest();
    file_watcher_.stop();
    tray_controller_.shutdown();
    main_window_.reset();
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

void AppCoordinator::hydrate_session_notes(const core::SessionSnapshot& snapshot,
                                           std::vector<std::string>* warnings_out,
                                           bool persist_default_note) {
    loaded_main_window_state_ = snapshot.main_window;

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
    for (const core::PopOutWindowState& p : snapshot.popouts) {
        if (store_.find(p.note_id) != nullptr) {
            pending_popout_states_.push_back(p);
        }
    }

    sync_file_watcher();
}

core::SessionLoadResult AppCoordinator::load_and_hydrate_session(
    std::vector<std::string>* warnings_out) {
    if (!has_valid_session_io(services_.session_io)) {
        core::SessionLoadResult res{};
        res.status = core::SessionLoadStatus::IoError;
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
    } else if (res.status == core::SessionLoadStatus::NotFound) {
        core::SessionSnapshot empty_snap{};
        hydrate_session_notes(empty_snap, warnings_out, true);
        (void)save_session_manifest();
    } else {
        // UnsupportedVersion / Corrupt / IoError: do NOT clobber existing session.ini or temp/1.md.
        core::SessionSnapshot empty_snap{};
        hydrate_session_notes(empty_snap, warnings_out, false);
    }
    return res;
}

void AppCoordinator::cache_main_window_state(core::MainWindowState state) noexcept {
    loaded_main_window_state_ = state;
}

core::SessionSnapshot AppCoordinator::build_session_snapshot() const {
    core::SessionSnapshot snap{};
    snap.format_version = core::kSessionFormatVersion;
    snap.next_note_id = store_.next_note_id();
    snap.active_note_id = active_note_id_;

    for (const core::NoteRecord& rec : store_.notes()) {
        if (rec.kind == core::NoteKind::Temporary) {
            snap.temp_notes.push_back(rec);
        } else {
            snap.opened_notes.push_back(core::OpenedNoteEntry{rec.id, rec.display_path});
        }
    }

    if (main_window_ && main_window_->hwnd() != nullptr) {
        snap.main_window = main_window_->capture_window_state();
    } else {
        snap.main_window = loaded_main_window_state_;
    }

    if (collect_popout_states_) {
        snap.popouts = collect_popout_states_();
    } else {
        for (const core::PopOutWindowState& p : pending_popout_states_) {
            if (store_.find(p.note_id) != nullptr) {
                snap.popouts.push_back(p);
            }
        }
    }
    return snap;
}

core::SessionSaveResult AppCoordinator::save_session_manifest() {
    if (!has_valid_session_io(services_.session_io)) {
        return core::SessionSaveResult{false, core::SessionSaveError::MissingCallback,
                                       "SessionIO unavailable"};
    }
    return core::save_session(services_.session_io, build_session_snapshot());
}

core::NoteId AppCoordinator::create_temporary_note() {
    const core::NoteId id = store_.create_temporary_note();
    if (id == core::kInvalidNoteId) {
        return core::kInvalidNoteId;
    }
    active_note_id_ = id;
    if (const core::NoteRecord* rec = store_.find(id);
        rec != nullptr && has_valid_session_io(services_.session_io)) {
        (void)core::save_temp_note(services_.session_io, *rec);
    }
    (void)save_session_manifest();
    return id;
}

bool AppCoordinator::rename_temporary_note(core::NoteId id, std::string_view new_title) {
    if (!store_.rename_temporary_note(id, new_title)) {
        return false;
    }
    (void)save_session_manifest();
    return true;
}

bool AppCoordinator::delete_temporary_note(core::NoteId id) {
    const core::NoteId prev_active = active_note_id_;
    if (active_note_id_ == id) {
        active_note_id_ = find_fallback_note_id(store_, id);
    }
    if (!store_.delete_temporary_note(id)) {
        active_note_id_ = prev_active;
        return false;
    }
    if (has_valid_session_io(services_.session_io)) {
        (void)core::delete_temp_note_file(services_.session_io, id);
    }
    if (on_close_popout_for_note_) {
        on_close_popout_for_note_(id);
    }
    ensure_valid_active_note();
    (void)save_session_manifest();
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

    active_note_id_ = open_res.note_id;
    if (!open_res.already_open) {
        sync_file_watcher();
        (void)save_session_manifest();
        return OpenFileOutcome{OpenFileStatus::Ok, open_res.note_id, {}};
    }
    return OpenFileOutcome{OpenFileStatus::AlreadyOpen, open_res.note_id, {}};
}

bool AppCoordinator::close_opened_note(core::NoteId id) {
    const core::NoteId prev_active = active_note_id_;
    if (active_note_id_ == id) {
        active_note_id_ = find_fallback_note_id(store_, id);
    }
    if (!store_.close_opened_note(id)) {
        active_note_id_ = prev_active;
        return false;
    }
    if (on_close_popout_for_note_) {
        on_close_popout_for_note_(id);
    }
    ensure_valid_active_note();
    sync_file_watcher();
    (void)save_session_manifest();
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
    if (rec->kind == core::NoteKind::Temporary && has_valid_session_io(services_.session_io)) {
        (void)core::save_temp_note(services_.session_io, *rec);
    }
    return rec->content_revision;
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
        if (has_valid_session_io(services_.session_io)) {
            (void)core::save_temp_note(services_.session_io, *rec);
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

    const core::SaveAsCommitResult commit =
        store_.commit_save_as(id, dest_abs_path_utf8, resolved_key);
    if (!commit.ok) {
        active_note_id_ = prev_active;
        return SaveAsOutcome{false, commit, "NoteStore commit_save_as failed"};
    }

    if (commit.obsolete_temp_file_id != core::kInvalidNoteId &&
        has_valid_session_io(services_.session_io)) {
        (void)core::delete_temp_note_file(services_.session_io, commit.obsolete_temp_file_id);
    }
    if (commit.evicted_id != core::kInvalidNoteId && on_close_popout_for_note_) {
        on_close_popout_for_note_(commit.evicted_id);
    }
    if (active_note_id_ == commit.evicted_id) {
        active_note_id_ = commit.surviving_id;
    }
    ensure_valid_active_note();

    sync_file_watcher();
    (void)save_session_manifest();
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

void AppCoordinator::set_popout_hooks(
    std::function<void(core::NoteId)> on_open_or_focus_popout,
    std::function<void(core::NoteId)> on_close_popout_for_note,
    std::function<std::vector<core::PopOutWindowState>()> collect_popout_states) {
    on_open_or_focus_popout_ = std::move(on_open_or_focus_popout);
    on_close_popout_for_note_ = std::move(on_close_popout_for_note);
    collect_popout_states_ = std::move(collect_popout_states);
}

void AppCoordinator::request_open_or_focus_popout(core::NoteId id) {
    if (on_open_or_focus_popout_ && id != core::kInvalidNoteId) {
        on_open_or_focus_popout_(id);
    }
}

void AppCoordinator::set_active_note_id(core::NoteId id) noexcept {
    if (id == core::kInvalidNoteId || store_.find(id) != nullptr) {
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
