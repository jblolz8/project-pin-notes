#include "ui/NoteDialogActions.hpp"

#include "platform/Utf8Win32.hpp"
#include "ui/AppCoordinator.hpp"

#include <commdlg.h>

#include <algorithm>
#include <cwchar>

namespace pin_notes::ui {

bool confirm_yes_no_dialog(
    HWND hwnd,
    std::wstring_view title,
    std::wstring_view msg,
    const std::function<bool(HWND, std::wstring_view, std::wstring_view)>* hook) {
    if (hook != nullptr && *hook) {
        return (*hook)(hwnd, title, msg);
    }
    std::wstring t(title);
    std::wstring m(msg);
    return ::MessageBoxW(hwnd, m.c_str(), t.c_str(), MB_YESNO | MB_ICONQUESTION) == IDYES;
}

std::optional<std::wstring> pick_save_file_dialog(
    HWND hwnd,
    std::wstring_view suggested_name,
    const std::function<std::optional<std::wstring>(HWND, std::wstring_view)>* hook) {
    if (hook != nullptr && *hook) {
        return (*hook)(hwnd, suggested_name);
    }
    std::wstring buf(32768, L'\0');
    const std::size_t copy_len = std::min(suggested_name.size(), buf.size() - 1);
    std::copy_n(suggested_name.data(), copy_len, buf.data());

    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd;
    ofn.lpstrFilter =
        L"Markdown (*.md)\0*.md\0Text (*.txt)\0*.txt\0All Files (*.*)\0*.*\0";
    ofn.lpstrFile = buf.data();
    ofn.nMaxFile = static_cast<DWORD>(buf.size());
    ofn.lpstrDefExt = L"md";
    ofn.Flags = OFN_NOCHANGEDIR | OFN_EXPLORER | OFN_OVERWRITEPROMPT;
    if (::GetSaveFileNameW(&ofn) == FALSE) {
        return std::nullopt;
    }
    buf.resize(std::wcslen(buf.c_str()));
    return buf;
}

std::wstring format_save_error_message(std::wstring_view base_message,
                                       std::string_view error_utf8) {
    std::wstring msg(base_message);
    if (!error_utf8.empty()) {
        if (auto wide_err = platform::utf8_to_wide(error_utf8);
            wide_err.has_value() && !wide_err->empty()) {
            msg += L"\n\nDetails: ";
            msg += *wide_err;
        }
    }
    return msg;
}

bool execute_save_note_action(HWND hwnd,
                              AppCoordinator& coordinator,
                              core::NoteId note_id,
                              const SaveDialogCallbacks& callbacks) {
    if (note_id == core::kInvalidNoteId) {
        return false;
    }
    const SaveNoteOutcome res = coordinator.save_note(note_id);
    if (res.status == SaveNoteStatus::Saved) {
        return true;
    }
    if (res.status == SaveNoteStatus::ReadOnly) {
        return false;
    }
    if (res.status == SaveNoteStatus::NeedsSaveAs) {
        return execute_save_note_as_action(hwnd, coordinator, note_id, callbacks);
    }
    coordinator.notify_user_message(
        hwnd, L"Pin Notes — Save",
        format_save_error_message(L"Failed to save the note to disk.", res.error),
        MB_OK | MB_ICONERROR);
    return false;
}

bool execute_save_note_as_action(HWND hwnd,
                                 AppCoordinator& coordinator,
                                 core::NoteId note_id,
                                 const SaveDialogCallbacks& callbacks) {
    if (hwnd == nullptr || ::IsWindow(hwnd) == FALSE) {
        return false;
    }
    const core::NoteRecord* rec = coordinator.store().find(note_id);
    if (rec == nullptr) {
        return false;
    }
    const bool is_temp = (rec->kind == core::NoteKind::Temporary);
    const std::wstring_view confirm_msg =
        is_temp ? L"Promote this Temporary Note to an Opened Note via Save As?"
                : L"Save this note to a new file path and rebind it in place?";
    if (!confirm_yes_no_dialog(hwnd, L"Pin Notes — Save As", confirm_msg,
                               callbacks.prompt_confirm_yes_no)) {
        return false;
    }

    // Re-verify window and note after modal confirmation (NoteStore::notes_ may have reallocated
    // or note_id may have been deleted/closed while the prompt pumped messages).
    if (hwnd == nullptr || ::IsWindow(hwnd) == FALSE) {
        return false;
    }
    rec = coordinator.store().find(note_id);
    if (rec == nullptr) {
        return false;
    }

    std::wstring suggested = L"note.md";
    if (auto conv = platform::utf8_to_wide(rec->title); conv.has_value() && !conv->empty()) {
        suggested = std::move(*conv);
    }
    const auto dest_wide = pick_save_file_dialog(hwnd, suggested, callbacks.pick_save_file);
    if (!dest_wide.has_value() || dest_wide->empty()) {
        return false;
    }
    if (hwnd == nullptr || ::IsWindow(hwnd) == FALSE ||
        coordinator.store().find(note_id) == nullptr) {
        return false;
    }
    const auto dest_utf8 = platform::wide_to_utf8(*dest_wide);
    if (!dest_utf8.has_value() || dest_utf8->empty()) {
        return false;
    }

    if (const auto collision = coordinator.preview_save_as_collision(note_id, *dest_utf8);
        collision.has_value()) {
        const core::NoteRecord* colliding = coordinator.store().find(*collision);
        const bool colliding_read_only =
            (colliding != nullptr && colliding->lock_mode == core::NoteLockMode::ReadOnly);
        if (!colliding_read_only) {
            if (!confirm_yes_no_dialog(
                    hwnd, L"Pin Notes — Replace Tracked Note",
                    L"That destination file is already open in Pin Notes. Overwrite and merge onto it?",
                    callbacks.prompt_confirm_yes_no)) {
                return false;
            }
            if (hwnd == nullptr || ::IsWindow(hwnd) == FALSE ||
                coordinator.store().find(note_id) == nullptr) {
                return false;
            }
        }
    }

    const SaveAsOutcome res = coordinator.save_note_as(note_id, *dest_utf8);
    if (!res.ok) {
        coordinator.notify_user_message(
            hwnd, L"Pin Notes — Save As",
            format_save_error_message(L"Failed to save the note to the selected path.", res.error),
            MB_OK | MB_ICONERROR);
        return false;
    }
    return true;
}

}  // namespace pin_notes::ui
