#pragma once

#include "core/NoteTypes.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace pin_notes::ui {

class AppCoordinator;

// Lightweight optional dialog hooks shared by MainWindow and PopOutWindow Save / Save As flows.
struct SaveDialogCallbacks {
    const std::function<bool(HWND parent, std::wstring_view title, std::wstring_view msg)>*
        prompt_confirm_yes_no = nullptr;
    const std::function<std::optional<std::wstring>(HWND parent, std::wstring_view suggested_name)>*
        pick_save_file = nullptr;
};

bool confirm_yes_no_dialog(
    HWND hwnd,
    std::wstring_view title,
    std::wstring_view msg,
    const std::function<bool(HWND, std::wstring_view, std::wstring_view)>* hook = nullptr);

std::optional<std::wstring> pick_save_file_dialog(
    HWND hwnd,
    std::wstring_view suggested_name,
    const std::function<std::optional<std::wstring>(HWND, std::wstring_view)>* hook = nullptr);

std::wstring format_save_error_message(std::wstring_view base_message,
                                       std::string_view error_utf8);

bool execute_save_note_action(HWND hwnd,
                              AppCoordinator& coordinator,
                              core::NoteId note_id,
                              const SaveDialogCallbacks& callbacks);

bool execute_save_note_as_action(HWND hwnd,
                                 AppCoordinator& coordinator,
                                 core::NoteId note_id,
                                 const SaveDialogCallbacks& callbacks);

}  // namespace pin_notes::ui
