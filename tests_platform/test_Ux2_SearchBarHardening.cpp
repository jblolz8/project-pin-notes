#include "TestFramework.hpp"

#include "ui/SearchBar.hpp"
#include "ui/Theme.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using pin_notes::ui::SearchBar;
using pin_notes::ui::SearchBarCallbacks;
using pin_notes::ui::default_win98_theme;
using pin_notes::ui::next_word_end;
using pin_notes::ui::prev_word_start;

constexpr wchar_t kSearchHardeningHostClass[] = L"PinNotesUx2SearchHardeningHost";

struct RoutingHostState {
    SearchBar* bar = nullptr;
    bool route_commands = true;
};

LRESULT CALLBACK routing_host_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    auto* st = reinterpret_cast<RoutingHostState*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (st != nullptr && st->route_commands && st->bar != nullptr && msg == WM_COMMAND) {
        if (st->bar->handle_command(wparam, lparam)) {
            return 0;
        }
    }
    return ::DefWindowProcW(hwnd, msg, wparam, lparam);
}

class ScopedRoutingHost {
public:
    explicit ScopedRoutingHost(SearchBar* bar, bool route_commands) {
        state_.bar = bar;
        state_.route_commands = route_commands;
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = &routing_host_proc;
        wc.hInstance = ::GetModuleHandleW(nullptr);
        wc.lpszClassName = kSearchHardeningHostClass;
        ::RegisterClassExW(&wc);
        hwnd_ = ::CreateWindowExW(0, kSearchHardeningHostClass, L"", WS_POPUP, 0, 0, 320, 80,
                                  nullptr, nullptr, ::GetModuleHandleW(nullptr), nullptr);
        if (hwnd_ != nullptr) {
            ::SetWindowLongPtrW(hwnd_, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&state_));
        }
    }

    ~ScopedRoutingHost() noexcept {
        if (hwnd_ != nullptr) {
            if (::GetCapture() == hwnd_) {
                ::ReleaseCapture();
            }
            ::SetWindowLongPtrW(hwnd_, GWLP_USERDATA, 0);
            ::DestroyWindow(hwnd_);
            hwnd_ = nullptr;
        }
    }

    ScopedRoutingHost(const ScopedRoutingHost&) = delete;
    ScopedRoutingHost& operator=(const ScopedRoutingHost&) = delete;
    ScopedRoutingHost(ScopedRoutingHost&&) = delete;
    ScopedRoutingHost& operator=(ScopedRoutingHost&&) = delete;

    HWND hwnd() const noexcept { return hwnd_; }

private:
    RoutingHostState state_{};
    HWND hwnd_ = nullptr;
};

std::wstring get_window_text_w(HWND hwnd) {
    if (hwnd == nullptr || ::IsWindow(hwnd) == FALSE) {
        return {};
    }
    const int len = ::GetWindowTextLengthW(hwnd);
    if (len <= 0) {
        return {};
    }
    std::wstring buf(static_cast<std::size_t>(len) + 1u, L'\0');
    const int got = ::GetWindowTextW(hwnd, buf.data(), len + 1);
    const int clamped = std::max(0, got);
    buf.resize(static_cast<std::size_t>(clamped));
    return buf;
}

constexpr bool is_high_surrogate(wchar_t c) noexcept {
    return c >= wchar_t{0xD800} && c <= wchar_t{0xDBFF};
}

constexpr bool is_low_surrogate(wchar_t c) noexcept {
    return c >= wchar_t{0xDC00} && c <= wchar_t{0xDFFF};
}

constexpr bool splits_surrogate_pair(std::wstring_view s, std::size_t index) noexcept {
    return index > 0 && index < s.size() && is_high_surrogate(s[index - 1]) &&
           is_low_surrogate(s[index]);
}

bool has_unpaired_surrogate(std::wstring_view s) noexcept {
    for (std::size_t i = 0; i < s.size(); ++i) {
        const wchar_t c = s[i];
        if (is_high_surrogate(c)) {
            if (i + 1 >= s.size() || !is_low_surrogate(s[i + 1])) {
                return true;
            }
            ++i;
        } else if (is_low_surrogate(c)) {
            return true;
        }
    }
    return false;
}

}  // namespace

TEST(SliceUx2_SearchBarHardening,
     ClearAndCommandContracts_SingleNotifyIdempotentHiddenHitAndForeignIdIgnored) {
    // Arrange
    SearchBar bar{};
    ScopedRoutingHost host(&bar, true);
    REQUIRE(host.hwnd() != nullptr);
    CHECK(::IsWindowVisible(host.hwnd()) == FALSE);

    std::vector<std::string> queries;
    SearchBarCallbacks cbs{};
    cbs.on_query_changed = [&](std::string q) { queries.push_back(std::move(q)); };

    REQUIRE(bar.create(host.hwnd(), ::GetModuleHandleW(nullptr), &default_win98_theme(), 1.0f,
                       std::uint16_t{3001}));
    bar.set_callbacks(std::move(cbs));
    bar.update_layout(RECT{4, 4, 240, 30}, true, 1.0f);
    REQUIRE(bar.edit_hwnd() != nullptr);
    const LONG empty_edit_right = bar.edit_rect_px().right;

    // Act / Assert: non-empty text reserves inline clear button and shrinks edit width.
    ::SetWindowTextW(bar.edit_hwnd(), L"alpha");
    CHECK_EQ(bar.query_utf8(), std::string("alpha"));
    CHECK(bar.has_query());
    CHECK(bar.edit_rect_px().right <= bar.clear_button_rect_px().left);
    CHECK(bar.edit_rect_px().right < empty_edit_right);

    const RECT clr = bar.clear_button_rect_px();
    REQUIRE(clr.right > clr.left && clr.bottom > clr.top);
    const int cx = static_cast<int>((clr.left + clr.right) / 2);
    const int cy = static_cast<int>((clr.top + clr.bottom) / 2);
    CHECK(bar.hit_clear_button(cx, cy));

    // Foreign control ID commands must be ignored without mutating query or notifying.
    const std::size_t count_before = queries.size();
    CHECK(!bar.handle_command(MAKEWPARAM(3002, EN_CHANGE), 0));
    CHECK(!bar.handle_command(MAKEWPARAM(3002, EN_SETFOCUS), 0));
    CHECK(!bar.handle_command(MAKEWPARAM(3002, EN_KILLFOCUS), 0));
    CHECK_EQ(bar.query_utf8(), std::string("alpha"));
    CHECK_EQ(queries.size(), count_before);

    // Collapsing while non-empty hides clear hit-testing while preserving query state.
    bar.update_layout(RECT{4, 4, 240, 30}, false, 1.0f);
    CHECK(!bar.hit_clear_button(cx, cy));
    CHECK(bar.clear_button_rect_px().right <= bar.clear_button_rect_px().left);
    CHECK_EQ(bar.query_utf8(), std::string("alpha"));

    // Re-expanding restores clear button geometry and hit-testing.
    bar.update_layout(RECT{4, 4, 240, 30}, true, 1.0f);
    CHECK(bar.clear_button_rect_px().right > bar.clear_button_rect_px().left);
    CHECK(bar.hit_clear_button(cx, cy));

    // First clear() notifies once and restores empty edit width; second clear() is a no-op.
    const std::size_t before_clear = queries.size();
    bar.clear();
    CHECK(bar.query_utf8().empty());
    CHECK(!bar.has_query());
    CHECK_EQ(bar.edit_rect_px().right, empty_edit_right);
    CHECK_EQ(queries.size(), before_clear + std::size_t{1});
    REQUIRE(!queries.empty());
    CHECK(queries.back().empty());

    bar.clear();
    CHECK_EQ(queries.size(), before_clear + std::size_t{1});

    // When parent drops WM_COMMAND, clear() still synchronizes state and fires once.
    SearchBar bar2{};
    ScopedRoutingHost non_routing(&bar2, false);
    REQUIRE(non_routing.hwnd() != nullptr);
    CHECK(::IsWindowVisible(non_routing.hwnd()) == FALSE);

    std::vector<std::string> queries2;
    SearchBarCallbacks cbs2{};
    cbs2.on_query_changed = [&](std::string q) { queries2.push_back(std::move(q)); };

    REQUIRE(bar2.create(non_routing.hwnd(), ::GetModuleHandleW(nullptr), &default_win98_theme(),
                        1.0f, std::uint16_t{3001}));
    bar2.set_callbacks(std::move(cbs2));
    bar2.update_layout(RECT{4, 4, 240, 30}, true, 1.0f);
    REQUIRE(bar2.edit_hwnd() != nullptr);

    ::SetWindowTextW(bar2.edit_hwnd(), L"beta");
    CHECK(bar2.handle_command(MAKEWPARAM(3001, EN_CHANGE), 0));
    CHECK_EQ(bar2.query_utf8(), std::string("beta"));

    const std::size_t before_clear2 = queries2.size();
    bar2.clear();
    CHECK(bar2.query_utf8().empty());
    CHECK(get_window_text_w(bar2.edit_hwnd()).empty());
    CHECK_EQ(queries2.size(), before_clear2 + std::size_t{1});
    REQUIRE(!queries2.empty());
    CHECK(queries2.back().empty());

    bar2.destroy();
    bar.destroy();
}

TEST(SliceUx2_SearchBarHardening,
     SurrogatePairWordDelete_NeverSplitsPairOrWipesQuery) {
    // Part A: Pure word-boundary helper table on valid and malformed surrogate strings.
    struct SurrogateProbe {
        std::wstring_view text;
        std::size_t caret;
    };

    const std::array<SurrogateProbe, 5> valid_probes = {{
        {L"\U0001F600", std::size_t{1}},
        {L"hi \U0001F600", std::size_t{4}},
        {L"a\U0001F600b", std::size_t{2}},
        {L"\U0001F600 \U0001F680", std::size_t{1}},
        {L"\U0001F600 \U0001F680", std::size_t{4}},
    }};

    for (const SurrogateProbe& probe : valid_probes) {
        const std::size_t prev = prev_word_start(probe.text, probe.caret);
        const std::size_t next = next_word_end(probe.text, probe.caret);
        CHECK(prev <= probe.text.size());
        CHECK(next <= probe.text.size());
        CHECK(!splits_surrogate_pair(probe.text, prev));
        CHECK(!splits_surrogate_pair(probe.text, next));
    }

    const std::array<std::wstring, 3> malformed_inputs = {{
        std::wstring(1, wchar_t{0xD83D}),
        std::wstring(1, wchar_t{0xDE00}),
        std::wstring{wchar_t{0xDE00}, wchar_t{0xD83D}},
    }};
    const std::array<std::size_t, 3> malformed_carets = {{
        std::size_t{0},
        std::size_t{1},
        std::size_t{2},
    }};

    for (const std::wstring& input : malformed_inputs) {
        for (std::size_t caret : malformed_carets) {
            const std::size_t prev = prev_word_start(input, caret);
            const std::size_t next = next_word_end(input, caret);
            CHECK(prev <= input.size());
            CHECK(next <= input.size());
        }
    }

    // Part B: Live hidden SearchBar with simulated Ctrl held during word delete.
    SearchBar bar{};
    ScopedRoutingHost host(&bar, true);
    REQUIRE(host.hwnd() != nullptr);
    CHECK(::IsWindowVisible(host.hwnd()) == FALSE);

    std::vector<std::string> queries;
    SearchBarCallbacks cbs{};
    cbs.on_query_changed = [&](std::string q) { queries.push_back(std::move(q)); };

    REQUIRE(bar.create(host.hwnd(), ::GetModuleHandleW(nullptr), &default_win98_theme(), 1.0f,
                       std::uint16_t{3001}));
    bar.set_callbacks(std::move(cbs));
    bar.set_key_state_hook([](int vk) -> SHORT {
        return (vk == VK_CONTROL) ? static_cast<SHORT>(0x8000) : SHORT{0};
    });
    bar.update_layout(RECT{4, 4, 240, 30}, true, 1.0f);
    HWND edit = bar.edit_hwnd();
    REQUIRE(edit != nullptr);

    // Case 1: Ctrl+Backspace inside trailing emoji deletes whole emoji without wiping query.
    ::SetWindowTextW(edit, L"hi \U0001F600");
    ::SendMessageW(edit, EM_SETSEL, 4, 4);
    ::SendMessageW(edit, WM_KEYDOWN, VK_BACK, 0);
    ::SendMessageW(edit, WM_CHAR, 0x7F, 0);
    const std::wstring text1 = get_window_text_w(edit);
    CHECK(!has_unpaired_surrogate(text1));
    CHECK(text1 == L"hi ");
    CHECK_EQ(bar.query_utf8(), std::string("hi "));
    CHECK(bar.clear_button_rect_px().right > bar.clear_button_rect_px().left);

    // Case 2: Ctrl+Delete inside trailing emoji deletes whole emoji without wiping query.
    ::SetWindowTextW(edit, L"hi \U0001F600");
    ::SendMessageW(edit, EM_SETSEL, 4, 4);
    ::SendMessageW(edit, WM_KEYDOWN, VK_DELETE, 0);
    const std::wstring text2 = get_window_text_w(edit);
    CHECK(!has_unpaired_surrogate(text2));
    CHECK(text2 == L"hi ");
    CHECK_EQ(bar.query_utf8(), std::string("hi "));

    // Case 3: Ctrl+Backspace inside embedded emoji leaves valid UTF-16 and non-empty query.
    ::SetWindowTextW(edit, L"a\U0001F600b");
    ::SendMessageW(edit, EM_SETSEL, 2, 2);
    ::SendMessageW(edit, WM_KEYDOWN, VK_BACK, 0);
    ::SendMessageW(edit, WM_CHAR, 0x7F, 0);
    const std::wstring text3 = get_window_text_w(edit);
    CHECK(!has_unpaired_surrogate(text3));
    CHECK(!bar.query_utf8().empty());

    // Case 4: Ctrl+Delete inside embedded emoji leaves valid UTF-16 and non-empty query.
    ::SetWindowTextW(edit, L"a\U0001F600b");
    ::SendMessageW(edit, EM_SETSEL, 2, 2);
    ::SendMessageW(edit, WM_KEYDOWN, VK_DELETE, 0);
    const std::wstring text4 = get_window_text_w(edit);
    CHECK(!has_unpaired_surrogate(text4));
    CHECK(!bar.query_utf8().empty());

    REQUIRE(!queries.empty());
    CHECK_EQ(queries.back(), bar.query_utf8());

    bar.destroy();
}

TEST(SliceUx2_SearchBarHardening,
     ClearPressCancelledByCollapseEscapeOrDestroy_ResetsPressedStateAndReuse) {
    // Arrange
    SearchBar bar{};
    ScopedRoutingHost host(&bar, true);
    REQUIRE(host.hwnd() != nullptr);
    CHECK(::IsWindowVisible(host.hwnd()) == FALSE);

    std::vector<std::string> queries;
    SearchBarCallbacks cbs{};
    cbs.on_query_changed = [&](std::string q) { queries.push_back(std::move(q)); };

    REQUIRE(bar.create(host.hwnd(), ::GetModuleHandleW(nullptr), &default_win98_theme(), 1.0f,
                       std::uint16_t{3001}));
    bar.set_callbacks(std::move(cbs));
    bar.update_layout(RECT{4, 4, 240, 30}, true, 1.0f);
    REQUIRE(bar.edit_hwnd() != nullptr);

    ::SetWindowTextW(bar.edit_hwnd(), L"alpha");
    CHECK_EQ(bar.query_utf8(), std::string("alpha"));
    const RECT clr = bar.clear_button_rect_px();
    REQUIRE(clr.right > clr.left && clr.bottom > clr.top);
    const int cx = static_cast<int>((clr.left + clr.right) / 2);
    const int cy = static_cast<int>((clr.top + clr.bottom) / 2);

    // Sub-step A: Collapse while pressed cancels pressed state and releases capture.
    REQUIRE(bar.handle_lbutton_down(cx, cy));
    bar.update_layout(RECT{}, false, 1.0f);
    CHECK(::GetCapture() != host.hwnd());
    bar.update_layout(RECT{4, 4, 240, 30}, true, 1.0f);
    CHECK_EQ(bar.handle_lbutton_up(cx, cy), false);
    CHECK_EQ(bar.query_utf8(), std::string("alpha"));

    // Sub-step B: Escape clear while pressed resets pressed state and capture before re-typing.
    REQUIRE(bar.handle_lbutton_down(cx, cy));
    ::SendMessageW(bar.edit_hwnd(), WM_KEYDOWN, VK_ESCAPE, 0);
    CHECK(bar.query_utf8().empty());
    CHECK(::GetCapture() != host.hwnd());
    ::SetWindowTextW(bar.edit_hwnd(), L"beta");
    CHECK_EQ(bar.query_utf8(), std::string("beta"));
    const RECT clr2 = bar.clear_button_rect_px();
    REQUIRE(clr2.right > clr2.left && clr2.bottom > clr2.top);
    const int cx2 = static_cast<int>((clr2.left + clr2.right) / 2);
    const int cy2 = static_cast<int>((clr2.top + clr2.bottom) / 2);
    CHECK_EQ(bar.handle_lbutton_up(cx2, cy2), false);
    CHECK_EQ(bar.query_utf8(), std::string("beta"));

    // Sub-step C: Destroy while pressed releases capture and leaves recreated bar clean.
    REQUIRE(bar.handle_lbutton_down(cx2, cy2));
    bar.destroy();
    CHECK(::GetCapture() != host.hwnd());
    CHECK(bar.edit_hwnd() == nullptr);

    REQUIRE(bar.create(host.hwnd(), ::GetModuleHandleW(nullptr), &default_win98_theme(), 1.0f,
                       std::uint16_t{3001}));
    bar.update_layout(RECT{4, 4, 240, 30}, true, 1.0f);
    REQUIRE(bar.edit_hwnd() != nullptr);
    CHECK(bar.query_utf8().empty());
    CHECK(bar.clear_button_rect_px().right <= bar.clear_button_rect_px().left);
    CHECK_EQ(bar.handle_lbutton_up(cx2, cy2), false);

    ::SetWindowTextW(bar.edit_hwnd(), L"gamma");
    CHECK_EQ(bar.query_utf8(), std::string("gamma"));
    REQUIRE(!queries.empty());
    CHECK_EQ(queries.back(), std::string("gamma"));

    bar.destroy();
}

TEST(SliceUx2_SearchBarHardening, TinyWellRects_NeverProduceInvertedSubRects) {
    // Arrange
    SearchBar bar{};
    ScopedRoutingHost host(&bar, true);
    REQUIRE(host.hwnd() != nullptr);
    CHECK(::IsWindowVisible(host.hwnd()) == FALSE);
    REQUIRE(bar.create(host.hwnd(), ::GetModuleHandleW(nullptr), &default_win98_theme(), 1.0f,
                       std::uint16_t{3001}));
    REQUIRE(bar.edit_hwnd() != nullptr);

    const std::array<const wchar_t*, 2> samples = {{L"", L"abc"}};
    const std::array<float, 3> dpis = {{1.0f, 1.5f, 2.0f}};
    const std::array<int, 8> widths = {{0, 2, 4, 6, 8, 12, 20, 48}};

    // Act / Assert
    for (const wchar_t* sample : samples) {
        ::SetWindowTextW(bar.edit_hwnd(), sample);
        const bool expect_query = (sample[0] != L'\0');
        CHECK_EQ(bar.has_query(), expect_query);

        for (float dpi : dpis) {
            for (int width : widths) {
                const RECT well{10, 10, 10 + width, 34};
                bar.update_layout(well, true, dpi);

                const RECT icon_rc = bar.icon_rect_px();
                const RECT edit_rc = bar.edit_rect_px();
                const RECT clear_rc = bar.clear_button_rect_px();
                const std::array<RECT, 3> sub_rects = {{icon_rc, edit_rc, clear_rc}};

                for (const RECT& r : sub_rects) {
                    CHECK(r.right >= r.left);
                    CHECK(r.bottom >= r.top);
                    if (r.right > r.left && r.bottom > r.top) {
                        CHECK(r.left >= well.left);
                        CHECK(r.right <= well.right);
                        CHECK(r.top >= well.top);
                        CHECK(r.bottom <= well.bottom);
                    }
                }

                const bool icon_non_empty =
                    icon_rc.right > icon_rc.left && icon_rc.bottom > icon_rc.top;
                const bool edit_non_empty =
                    edit_rc.right > edit_rc.left && edit_rc.bottom > edit_rc.top;
                const bool clear_non_empty =
                    clear_rc.right > clear_rc.left && clear_rc.bottom > clear_rc.top;

                if (icon_non_empty && edit_non_empty) {
                    CHECK(icon_rc.right <= edit_rc.left);
                }
                if (edit_non_empty && clear_non_empty) {
                    CHECK(edit_rc.right <= clear_rc.left);
                }
            }
        }
    }

    bar.destroy();
    CHECK(bar.edit_hwnd() == nullptr);
}

TEST(SliceUx2_SearchBarHardening,
     UnpairedSurrogateConsistency_MidPairSelectionDelete_ReentrantClearAndAltGr) {
    SearchBar bar{};
    ScopedRoutingHost host(&bar, true);
    REQUIRE(host.hwnd() != nullptr);
    CHECK(::IsWindowVisible(host.hwnd()) == FALSE);

    bool trigger_reentrant_clear = false;
    int reentrant_callbacks = 0;
    SearchBarCallbacks cbs{};
    cbs.on_query_changed = [&](std::string q) {
        if (trigger_reentrant_clear && q == "boom") {
            ++reentrant_callbacks;
            bar.clear();
        }
    };

    bool fake_ctrl = false;
    bool fake_alt = false;
    REQUIRE(bar.create(host.hwnd(), ::GetModuleHandleW(nullptr), &default_win98_theme(), 1.0f,
                       std::uint16_t{3001}));
    bar.set_callbacks(std::move(cbs));
    bar.set_key_state_hook([&](int vk) -> SHORT {
        if (vk == VK_CONTROL && fake_ctrl) {
            return static_cast<SHORT>(0x8000);
        }
        if (vk == VK_MENU && fake_alt) {
            return static_cast<SHORT>(0x8000);
        }
        return SHORT{0};
    });
    bar.update_layout(RECT{4, 4, 240, 30}, true, 1.0f);
    HWND edit = bar.edit_hwnd();
    REQUIRE(edit != nullptr);

    // (a) Lone unpaired surrogate keeps query_utf8_ non-empty, keeps clear button visible, and
    // clears cleanly on VK_ESCAPE.
    const std::wstring lone_high{L'a', wchar_t{0xD83D}};
    ::SetWindowTextW(edit, lone_high.c_str());
    CHECK(bar.has_query());
    CHECK_EQ(bar.query_utf8(), std::string("a\xEF\xBF\xBD"));
    CHECK(bar.clear_button_rect_px().right > bar.clear_button_rect_px().left);

    ::SendMessageW(edit, WM_KEYDOWN, VK_ESCAPE, 0);
    CHECK(!bar.has_query());
    CHECK(bar.query_utf8().empty());
    CHECK(get_window_text_w(edit).empty());
    CHECK(bar.clear_button_rect_px().right <= bar.clear_button_rect_px().left);

    // (b) Mid-pair selection [2, 4) inside L"x\U0001F600\U0001F680y" expands to full pairs on
    // Ctrl+Backspace and Ctrl+Delete, leaving valid UTF-16 L"xy".
    fake_ctrl = true;
    ::SetWindowTextW(edit, L"x\U0001F600\U0001F680y");
    ::SendMessageW(edit, EM_SETSEL, 2, 4);
    ::SendMessageW(edit, WM_KEYDOWN, VK_BACK, 0);
    ::SendMessageW(edit, WM_CHAR, 0x7F, 0);
    const std::wstring after_bs = get_window_text_w(edit);
    CHECK(!has_unpaired_surrogate(after_bs));
    CHECK(after_bs == L"xy");
    CHECK_EQ(bar.query_utf8(), std::string("xy"));

    ::SetWindowTextW(edit, L"x\U0001F600\U0001F680y");
    ::SendMessageW(edit, EM_SETSEL, 2, 4);
    ::SendMessageW(edit, WM_KEYDOWN, VK_DELETE, 0);
    const std::wstring after_del = get_window_text_w(edit);
    CHECK(!has_unpaired_surrogate(after_del));
    CHECK(after_del == L"xy");
    CHECK_EQ(bar.query_utf8(), std::string("xy"));

    // (c) AltGr (Ctrl+Alt both held) must not hijack 'A' select-all or word delete.
    fake_alt = true;
    ::SetWindowTextW(edit, L"alpha beta");
    ::SendMessageW(edit, EM_SETSEL, 5, 5);
    ::SendMessageW(edit, WM_KEYDOWN, 'A', 0);
    DWORD sel_s = 0;
    DWORD sel_e = 0;
    ::SendMessageW(edit, EM_GETSEL, reinterpret_cast<WPARAM>(&sel_s),
                   reinterpret_cast<LPARAM>(&sel_e));
    CHECK_EQ(sel_s, DWORD{5});
    CHECK_EQ(sel_e, DWORD{5});
    ::SendMessageW(edit, WM_KEYDOWN, VK_BACK, 0);
    CHECK(get_window_text_w(edit) == L"alpha beta");
    fake_ctrl = false;
    fake_alt = false;

    // (d) Re-entrant clear() inside on_query_changed terminates cleanly.
    trigger_reentrant_clear = true;
    ::SetWindowTextW(edit, L"boom");
    CHECK_EQ(reentrant_callbacks, 1);
    CHECK(bar.query_utf8().empty());
    CHECK(get_window_text_w(edit).empty());

    bar.destroy();
}
