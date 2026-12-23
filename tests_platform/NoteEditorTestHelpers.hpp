#pragma once

#include "PlatformTestHelpers.hpp"

#include "core/NoteTypes.hpp"
#include "ui/NoteEditorHost.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <richedit.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

namespace pin_notes::test_platform {

// Strictly hidden test parent reusing ScopedHiddenWindow and forwarding WM_COMMAND
// to one or two NoteEditorHost instances (zero visible windows).
class ScopedCommandHost {
public:
    explicit ScopedCommandHost(std::wstring_view tag,
                               ui::NoteEditorHost* editor,
                               ui::NoteEditorHost* secondary_editor = nullptr)
        : window_(tag), editor_(editor), secondary_editor_(secondary_editor) {
        if (!window_.valid()) {
            return;
        }
        ::SetWindowLongPtrW(window_.hwnd(), GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));
        prev_proc_ = reinterpret_cast<WNDPROC>(::SetWindowLongPtrW(
            window_.hwnd(), GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&ScopedCommandHost::wnd_proc)));
    }

    ~ScopedCommandHost() noexcept {
        if (window_.valid()) {
            if (prev_proc_ != nullptr) {
                ::SetWindowLongPtrW(window_.hwnd(), GWLP_WNDPROC,
                                    reinterpret_cast<LONG_PTR>(prev_proc_));
            }
            ::SetWindowLongPtrW(window_.hwnd(), GWLP_USERDATA, 0);
        }
    }

    ScopedCommandHost(const ScopedCommandHost&) = delete;
    ScopedCommandHost& operator=(const ScopedCommandHost&) = delete;

    bool valid() const noexcept { return window_.valid(); }
    HWND hwnd() const noexcept { return window_.hwnd(); }

private:
    static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
        auto* self = reinterpret_cast<ScopedCommandHost*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (self != nullptr) {
            if (msg == WM_COMMAND) {
                if (self->editor_ != nullptr) {
                    self->editor_->handle_command(wparam, lparam);
                }
                if (self->secondary_editor_ != nullptr) {
                    self->secondary_editor_->handle_command(wparam, lparam);
                }
            }
            if (self->prev_proc_ != nullptr) {
                return ::CallWindowProcW(self->prev_proc_, hwnd, msg, wparam, lparam);
            }
        }
        return ::DefWindowProcW(hwnd, msg, wparam, lparam);
    }

    ScopedHiddenWindow window_;
    ui::NoteEditorHost* editor_ = nullptr;
    ui::NoteEditorHost* secondary_editor_ = nullptr;
    WNDPROC prev_proc_ = nullptr;
};

inline core::NoteRecord make_editor_note(core::NoteId id,
                                         std::string body,
                                         core::LineEnding eol,
                                         std::uint64_t revision = 1,
                                         core::NoteKind kind = core::NoteKind::Opened,
                                         std::string title = "note.md") {
    core::NoteRecord rec{};
    rec.id = id;
    rec.kind = kind;
    rec.title = std::move(title);
    rec.body = std::move(body);
    rec.line_ending = eol;
    rec.content_revision = revision;
    return rec;
}

inline void simulate_user_replace(HWND edit_hwnd,
                                  LONG start,
                                  LONG end,
                                  const wchar_t* replacement) {
    CHARRANGE cr{start, end};
    ::SendMessageW(edit_hwnd, EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&cr));
    ::SendMessageW(edit_hwnd, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(replacement));
}

inline CHARRANGE get_editor_selection(HWND edit_hwnd) {
    CHARRANGE cr{-1, -1};
    ::SendMessageW(edit_hwnd, EM_EXGETSEL, 0, reinterpret_cast<LPARAM>(&cr));
    return cr;
}

}  // namespace pin_notes::test_platform
