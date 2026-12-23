#pragma once

#include "core/LayoutModel.hpp"
#include "core/NoteTypes.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <span>

namespace pin_notes::ui {

// Exhaustive conversion from core::ChromeHitZone to Win32 WM_NCHITTEST HT* codes.
LRESULT chrome_hit_zone_to_win32(core::ChromeHitZone zone) noexcept;

// Removes standard Win32 non-client frame while clamping maximized client area to monitor work area.
LRESULT handle_nc_calc_size(HWND hwnd, WPARAM wparam, LPARAM lparam) noexcept;

// Translates signed multi-monitor screen coordinates from WM_NCHITTEST into window-local physical
// pixels and queries core::hit_test_chrome.
LRESULT handle_nc_hit_test(HWND hwnd,
                           LPARAM lparam,
                           const core::ChromeHitConfig& config,
                           std::span<const core::RectPx> interactive_caption_rects = {}) noexcept;

// Applies the OS-suggested RECT from WM_DPICHANGED without activating or altering Z-order.
void handle_dpi_changed(HWND hwnd, LPARAM lparam) noexcept;

// Captures restored window bounds strictly via GetWindowPlacement::rcNormalPosition.
// Note: Win32 rcNormalPosition is expressed in workspace coordinates (taskbar-offset, not raw
// screen coordinates). Returns default core::WindowBounds{} on null/invalid HWND or API failure.
core::WindowBounds capture_normal_window_bounds(HWND hwnd) noexcept;

// Returns GetDpiForWindow(hwnd) / 96.0f, falling back to 1.0f if unavailable.
float get_window_dpi_scale(HWND hwnd) noexcept;

}  // namespace pin_notes::ui
