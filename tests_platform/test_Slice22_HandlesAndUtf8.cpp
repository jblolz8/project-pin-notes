#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>

#include "TestFramework.hpp"
#include "platform/Utf8Win32.hpp"
#include "platform/Win32Handles.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using pin_notes::platform::UniqueCoTaskMem;
using pin_notes::platform::UniqueGdiObject;
using pin_notes::platform::UniqueHIcon;
using pin_notes::platform::UniqueHMenu;
using pin_notes::platform::UniqueHandle;
using pin_notes::platform::UniqueRegKey;
using pin_notes::platform::UniqueWin32Resource;
using pin_notes::platform::is_valid_handle;
using pin_notes::platform::utf8_to_wide;
using pin_notes::platform::wide_to_utf8;

struct RecordingHandleTraits {
    static inline std::vector<HANDLE> closed_handles;

    static bool is_valid(HANDLE handle) noexcept {
        return is_valid_handle(handle);
    }

    static void close(HANDLE handle) noexcept {
        closed_handles.push_back(handle);
    }
};

struct ClosedHandlesGuard {
    ClosedHandlesGuard() {
        RecordingHandleTraits::closed_handles.clear();
        RecordingHandleTraits::closed_handles.reserve(16);
    }

    ~ClosedHandlesGuard() {
        RecordingHandleTraits::closed_handles.clear();
    }

    ClosedHandlesGuard(const ClosedHandlesGuard&) = delete;
    ClosedHandlesGuard& operator=(const ClosedHandlesGuard&) = delete;
};

template <typename T>
void self_move_assign(T& target, T& source) noexcept {
    target = std::move(source);
}

HFONT make_test_font(std::size_t index) noexcept {
    return ::CreateFontW(-12 - static_cast<int>(index % 8u), 0, 0, 0, FW_NORMAL,
                         FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                         CLIP_DEFAULT_PRECIS, DEFAULT_QUALITY,
                         DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
}

HICON make_test_icon() noexcept {
    return ::CopyIcon(::LoadIconW(nullptr, IDI_APPLICATION));
}

wchar_t* make_test_mem(std::size_t index) noexcept {
    auto* ptr = static_cast<wchar_t*>(::CoTaskMemAlloc(64));
    if (ptr != nullptr) {
        ptr[0] = static_cast<wchar_t>(L'A' + static_cast<wchar_t>(index % 26u));
        ptr[1] = L'\0';
    }
    return ptr;
}

void append_utf8(std::string& out, std::uint32_t cp) {
    if (cp <= 0x7Fu) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFu) {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0xFFFFu) {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else {
        out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
}

void append_utf16(std::wstring& out, std::uint32_t cp) {
    if (cp <= 0xFFFFu) {
        out.push_back(static_cast<wchar_t>(cp));
    } else {
        const std::uint32_t adjusted = cp - 0x10000u;
        out.push_back(static_cast<wchar_t>(0xD800u + (adjusted >> 10)));
        out.push_back(static_cast<wchar_t>(0xDC00u + (adjusted & 0x3FFu)));
    }
}

std::uint32_t next_valid_scalar(std::mt19937_64& rng) {
    // Valid Unicode scalar count: 0x110000 - 0x800 (surrogates D800..DFFF excluded) = 0x10F800.
    const std::uint32_t index = static_cast<std::uint32_t>(rng() % 0x10F800u);
    return index >= 0xD800u ? index + 0x800u : index;
}

}  // namespace

TEST(Win32Handles, CustomTraitsExactCloseCountsOnOverwritePutSwapAndInvalidSentinel) {
    // Arrange
    ClosedHandlesGuard guard;
    const HANDLE kH1 = reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(0x1010));
    const HANDLE kH2 = reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(0x2020));
    const HANDLE kH3 = reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(0x3030));
    const HANDLE kH4 = reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(0x4040));
    using TestHandle = UniqueWin32Resource<HANDLE, RecordingHandleTraits>;

    // Step 1: occupied move-assign closes prior target handle exactly once.
    TestHandle a{kH1};
    TestHandle b{kH2};
    a = std::move(b);
    CHECK(RecordingHandleTraits::closed_handles == (std::vector<HANDLE>{kH1}));
    CHECK(a.get() == kH2);
    CHECK(!static_cast<bool>(b));

    // Step 2: occupied put() closes prior handle and returns a cleared slot.
    HANDLE* slot = a.put();
    CHECK(RecordingHandleTraits::closed_handles == (std::vector<HANDLE>{kH1, kH2}));
    REQUIRE(slot != nullptr);
    CHECK(*slot == nullptr);
    *slot = kH3;
    CHECK(a.get() == kH3);
    CHECK(static_cast<bool>(a));

    // Step 3: self-reset does not close; occupied reset closes prior handle.
    a.reset(kH3);
    CHECK_EQ(RecordingHandleTraits::closed_handles.size(), std::size_t{2});
    CHECK(a.get() == kH3);
    a.reset(kH4);
    CHECK(RecordingHandleTraits::closed_handles == (std::vector<HANDLE>{kH1, kH2, kH3}));
    CHECK(a.get() == kH4);

    // Step 4: INVALID_HANDLE_VALUE written via put() is treated as invalid and never closed.
    {
        TestHandle c{};
        *c.put() = INVALID_HANDLE_VALUE;
        CHECK(!static_cast<bool>(c));
        CHECK(c.get() == nullptr);
        CHECK(c.release() == nullptr);
        *c.put() = INVALID_HANDLE_VALUE;
    }
    CHECK_EQ(RecordingHandleTraits::closed_handles.size(), std::size_t{3});

    // Step 5: swap transfers ownership without closing; exit destroys e then d.
    {
        TestHandle d{kH1};
        TestHandle e{kH2};
        d.swap(e);
        CHECK_EQ(RecordingHandleTraits::closed_handles.size(), std::size_t{3});
        CHECK(d.get() == kH2);
        CHECK(e.get() == kH1);
    }
    CHECK(RecordingHandleTraits::closed_handles ==
          (std::vector<HANDLE>{kH1, kH2, kH3, kH1, kH2}));
}

TEST(Win32Handles, RealHandleOccupiedOverwritePutResetAndInvalidSlot_DestroysPrior) {
    // UniqueHMenu: occupied move-assign, occupied put(), overwrite with empty.
    const HMENU raw_m1 = ::CreatePopupMenu();
    const HMENU raw_m2 = ::CreatePopupMenu();
    REQUIRE(raw_m1 != nullptr);
    REQUIRE(raw_m2 != nullptr);
    UniqueHMenu m1{raw_m1};
    UniqueHMenu m2{raw_m2};
    CHECK(::IsMenu(raw_m1) != FALSE);
    CHECK(::IsMenu(raw_m2) != FALSE);

    m1 = std::move(m2);
    CHECK(!static_cast<bool>(m2));
    CHECK(m1.get() == raw_m2);
    CHECK(::IsMenu(raw_m2) != FALSE);
    CHECK(::IsMenu(raw_m1) == FALSE);

    HMENU* menu_slot = m1.put();
    REQUIRE(menu_slot != nullptr);
    CHECK(!static_cast<bool>(m1));
    CHECK(*menu_slot == nullptr);
    CHECK(::IsMenu(raw_m2) == FALSE);

    const HMENU raw_m3 = ::CreatePopupMenu();
    REQUIRE(raw_m3 != nullptr);
    *menu_slot = raw_m3;
    CHECK(m1.get() == raw_m3);
    CHECK(::IsMenu(raw_m3) != FALSE);

    m1 = UniqueHMenu{};
    CHECK(!static_cast<bool>(m1));
    CHECK(::IsMenu(raw_m3) == FALSE);

    // UniqueGdiObject<HRGN>: reset(release()), self-reset, empty reset.
    // Note: Windows GDI retains deleted CreateSolidBrush handles in its user-mode brush lookaside
    // cache (so GetObjectType(deleted_brush) can still report OBJ_BRUSH). HRGN is not cached in
    // the solid-brush lookaside table, so DeleteObject + GdiFlush deterministically clears its type.
    const HRGN raw_r1 = ::CreateRectRgn(0, 0, 10, 10);
    const HRGN raw_r2 = ::CreateRectRgn(5, 5, 20, 20);
    REQUIRE(raw_r1 != nullptr);
    REQUIRE(raw_r2 != nullptr);
    UniqueGdiObject<HRGN> r1{raw_r1};
    UniqueGdiObject<HRGN> r2{raw_r2};
    CHECK_EQ(::GetObjectType(raw_r1), static_cast<DWORD>(OBJ_REGION));
    CHECK_EQ(::GetObjectType(raw_r2), static_cast<DWORD>(OBJ_REGION));

    r1.reset(r2.release());
    ::GdiFlush();
    CHECK_EQ(::GetObjectType(raw_r1), DWORD{0});
    CHECK_EQ(::GetObjectType(raw_r2), static_cast<DWORD>(OBJ_REGION));

    r1.reset(r1.get());
    ::GdiFlush();
    CHECK_EQ(::GetObjectType(raw_r2), static_cast<DWORD>(OBJ_REGION));

    r1.reset();
    ::GdiFlush();
    CHECK_EQ(::GetObjectType(raw_r2), DWORD{0});

    // UniqueHandle: INVALID_HANDLE_VALUE via put() and swap with valid event.
    const HANDLE raw_e1 = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    REQUIRE(is_valid_handle(raw_e1));
    UniqueHandle ev1{raw_e1};

    HANDLE* ev_slot = ev1.put();
    REQUIRE(ev_slot != nullptr);
    *ev_slot = INVALID_HANDLE_VALUE;
    CHECK(!static_cast<bool>(ev1));
    CHECK(ev1.get() == nullptr);
    CHECK(ev1.release() == nullptr);

    *ev1.put() = INVALID_HANDLE_VALUE;
    const HANDLE raw_e2 = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    REQUIRE(is_valid_handle(raw_e2));
    UniqueHandle ev2{raw_e2};

    ev1.swap(ev2);
    CHECK(ev1.get() == raw_e2);
    CHECK(::SetEvent(ev1.get()) != FALSE);
    CHECK(!static_cast<bool>(ev2));
    CHECK(ev2.get() == nullptr);
}

TEST(Win32Handles, OccupiedOverwriteAndChurnSoak_ZeroGdiUserOrKernelLeaks) {
    // Hold 1 sentinel HBRUSH and 1 sentinel HMENU for the full test lifetime.
    UniqueGdiObject<HBRUSH> sentinel_brush{::CreateSolidBrush(RGB(1, 2, 3))};
    UniqueHMenu sentinel_menu{::CreatePopupMenu()};
    REQUIRE(static_cast<bool>(sentinel_brush));
    REQUIRE(static_cast<bool>(sentinel_menu));

    // Warm up simultaneous alloc/free cycles matching peak live concurrency (3 per GDI type)
    // so Windows GDI's user-mode lookaside caches settle before snapshotting baselines.
    {
        UniqueHandle warm_ev{::CreateEventW(nullptr, TRUE, FALSE, nullptr)};
        UniqueGdiObject<HBRUSH> warm_brush1{::CreateSolidBrush(RGB(5, 6, 7))};
        UniqueGdiObject<HBRUSH> warm_brush2{::CreateSolidBrush(RGB(15, 16, 17))};
        UniqueGdiObject<HBRUSH> warm_brush3{::CreateSolidBrush(RGB(25, 26, 27))};
        UniqueGdiObject<HPEN> warm_pen1{::CreatePen(PS_SOLID, 1, RGB(8, 9, 10))};
        UniqueGdiObject<HPEN> warm_pen2{::CreatePen(PS_SOLID, 1, RGB(18, 19, 20))};
        UniqueGdiObject<HPEN> warm_pen3{::CreatePen(PS_SOLID, 1, RGB(28, 29, 30))};
        UniqueGdiObject<HFONT> warm_font1{make_test_font(0)};
        UniqueGdiObject<HFONT> warm_font2{make_test_font(1)};
        UniqueGdiObject<HFONT> warm_font3{make_test_font(2)};
        UniqueHMenu warm_menu1{::CreatePopupMenu()};
        UniqueHMenu warm_menu2{::CreatePopupMenu()};
        UniqueHIcon warm_icon1{make_test_icon()};
        UniqueHIcon warm_icon2{make_test_icon()};
        UniqueCoTaskMem<wchar_t> warm_mem{make_test_mem(0)};
        UniqueRegKey warm_reg{};
        const LSTATUS warm_status = ::RegOpenKeyExW(
            HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion",
            0, KEY_READ, warm_reg.put());
        CHECK_EQ(warm_status, static_cast<LSTATUS>(ERROR_SUCCESS));
        REQUIRE(static_cast<bool>(warm_ev));
        REQUIRE(static_cast<bool>(warm_brush1) && static_cast<bool>(warm_brush2) &&
                static_cast<bool>(warm_brush3));
        REQUIRE(static_cast<bool>(warm_pen1) && static_cast<bool>(warm_pen2) &&
                static_cast<bool>(warm_pen3));
        REQUIRE(static_cast<bool>(warm_font1) && static_cast<bool>(warm_font2) &&
                static_cast<bool>(warm_font3));
        REQUIRE(static_cast<bool>(warm_menu1) && static_cast<bool>(warm_menu2));
        REQUIRE(static_cast<bool>(warm_icon1) && static_cast<bool>(warm_icon2));
        REQUIRE(static_cast<bool>(warm_mem));
        REQUIRE(static_cast<bool>(warm_reg));
    }
    ::GdiFlush();

    const HANDLE process = ::GetCurrentProcess();
    const DWORD base_gdi = ::GetGuiResources(process, GR_GDIOBJECTS);
    const DWORD base_user = ::GetGuiResources(process, GR_USEROBJECTS);
    DWORD base_handles = 0;
    REQUIRE(::GetProcessHandleCount(process, &base_handles) != FALSE);
    CHECK(base_gdi >= DWORD{1});
    CHECK(base_user >= DWORD{1});

    {
        std::mt19937_64 rng(0x5748414E444C4501ULL);

        UniqueHandle ev_a{::CreateEventW(nullptr, TRUE, FALSE, nullptr)};
        UniqueHandle ev_b{::CreateEventW(nullptr, TRUE, FALSE, nullptr)};
        UniqueGdiObject<HBRUSH> brush_a{::CreateSolidBrush(RGB(11, 22, 33))};
        UniqueGdiObject<HBRUSH> brush_b{::CreateSolidBrush(RGB(44, 55, 66))};
        UniqueGdiObject<HPEN> pen_a{::CreatePen(PS_SOLID, 1, RGB(12, 34, 56))};
        UniqueGdiObject<HPEN> pen_b{::CreatePen(PS_SOLID, 1, RGB(78, 90, 12))};
        UniqueGdiObject<HFONT> font_a{make_test_font(0)};
        UniqueGdiObject<HFONT> font_b{make_test_font(1)};
        UniqueHMenu menu_a{::CreatePopupMenu()};
        UniqueHMenu menu_b{::CreatePopupMenu()};
        UniqueHIcon icon_a{make_test_icon()};
        UniqueHIcon icon_b{make_test_icon()};
        UniqueCoTaskMem<wchar_t> mem_a{make_test_mem(0)};
        UniqueCoTaskMem<wchar_t> mem_b{make_test_mem(1)};
        UniqueRegKey reg_key{};

        REQUIRE(static_cast<bool>(ev_a) && static_cast<bool>(ev_b));
        REQUIRE(static_cast<bool>(brush_a) && static_cast<bool>(brush_b));
        REQUIRE(static_cast<bool>(pen_a) && static_cast<bool>(pen_b));
        REQUIRE(static_cast<bool>(font_a) && static_cast<bool>(font_b));
        REQUIRE(static_cast<bool>(menu_a) && static_cast<bool>(menu_b));
        REQUIRE(static_cast<bool>(icon_a) && static_cast<bool>(icon_b));
        REQUIRE(static_cast<bool>(mem_a) && static_cast<bool>(mem_b));

        for (std::size_t i = 0; i < std::size_t{512}; ++i) {
            const std::uint64_t op = rng() % 6u;

            UniqueHandle fresh_ev{::CreateEventW(nullptr, TRUE, FALSE, nullptr)};
            REQUIRE(static_cast<bool>(fresh_ev));
            HANDLE raw_dup = nullptr;
            REQUIRE(::DuplicateHandle(process, fresh_ev.get(), process,
                                      &raw_dup, 0, FALSE, DUPLICATE_SAME_ACCESS) != FALSE);
            UniqueHandle fresh_dup{raw_dup};

            UniqueGdiObject<HBRUSH> fresh_brush{::CreateSolidBrush(RGB(
                static_cast<BYTE>((i * 3u) & 0xFFu),
                static_cast<BYTE>((i * 7u) & 0xFFu),
                static_cast<BYTE>(90u)))};
            UniqueGdiObject<HPEN> fresh_pen{::CreatePen(PS_SOLID, 1, RGB(
                static_cast<BYTE>(i & 0xFFu),
                static_cast<BYTE>(64u),
                static_cast<BYTE>(128u)))};
            UniqueGdiObject<HFONT> fresh_font{make_test_font(i)};
            UniqueHMenu fresh_menu{::CreatePopupMenu()};
            UniqueHIcon fresh_icon{make_test_icon()};
            UniqueCoTaskMem<wchar_t> fresh_mem{make_test_mem(i)};

            REQUIRE(static_cast<bool>(fresh_brush));
            REQUIRE(static_cast<bool>(fresh_pen));
            REQUIRE(static_cast<bool>(fresh_font));
            REQUIRE(static_cast<bool>(fresh_menu));
            REQUIRE(static_cast<bool>(fresh_icon));
            REQUIRE(static_cast<bool>(fresh_mem));

            switch (op) {
                case 0:
                    *ev_a.put() = fresh_ev.release();
                    *ev_b.put() = fresh_dup.release();
                    *brush_a.put() = fresh_brush.release();
                    *pen_a.put() = fresh_pen.release();
                    *font_a.put() = fresh_font.release();
                    *menu_a.put() = fresh_menu.release();
                    *icon_a.put() = fresh_icon.release();
                    *mem_a.put() = fresh_mem.release();
                    break;
                case 1:
                    ev_a.reset(fresh_ev.release());
                    ev_b.reset(fresh_dup.release());
                    brush_a.reset(fresh_brush.release());
                    pen_a.reset(fresh_pen.release());
                    font_a.reset(fresh_font.release());
                    menu_a.reset(fresh_menu.release());
                    icon_a.reset(fresh_icon.release());
                    mem_a.reset(fresh_mem.release());
                    break;
                case 2:
                    ev_a = std::move(ev_b);
                    ev_b = std::move(fresh_ev);
                    ev_a.reset(fresh_dup.release());
                    brush_a = std::move(brush_b);
                    brush_b = std::move(fresh_brush);
                    pen_a = std::move(pen_b);
                    pen_b = std::move(fresh_pen);
                    font_a = std::move(font_b);
                    font_b = std::move(fresh_font);
                    menu_a = std::move(menu_b);
                    menu_b = std::move(fresh_menu);
                    icon_a = std::move(icon_b);
                    icon_b = std::move(fresh_icon);
                    mem_a = std::move(mem_b);
                    mem_b = std::move(fresh_mem);
                    break;
                case 3:
                    ev_a.swap(ev_b);
                    ev_b.reset(fresh_dup.release());
                    brush_a.swap(brush_b);
                    brush_b.reset(fresh_brush.release());
                    pen_a.swap(pen_b);
                    pen_b.reset(fresh_pen.release());
                    font_a.swap(font_b);
                    font_b.reset(fresh_font.release());
                    menu_a.swap(menu_b);
                    menu_b.reset(fresh_menu.release());
                    icon_a.swap(icon_b);
                    icon_b.reset(fresh_icon.release());
                    mem_a.swap(mem_b);
                    mem_b.reset(fresh_mem.release());
                    break;
                case 4:
                    self_move_assign(ev_a, ev_a);
                    ev_b.reset(fresh_ev.release());
                    self_move_assign(brush_a, brush_a);
                    brush_b.reset(fresh_brush.release());
                    self_move_assign(pen_a, pen_a);
                    pen_b.reset(fresh_pen.release());
                    self_move_assign(font_a, font_a);
                    font_b.reset(fresh_font.release());
                    self_move_assign(menu_a, menu_a);
                    menu_b.reset(fresh_menu.release());
                    self_move_assign(icon_a, icon_a);
                    icon_b.reset(fresh_icon.release());
                    self_move_assign(mem_a, mem_a);
                    mem_b.reset(fresh_mem.release());
                    break;
                case 5:
                default:
                    ev_a.reset(INVALID_HANDLE_VALUE);
                    CHECK(!static_cast<bool>(ev_a));
                    CHECK(ev_a.get() == nullptr);
                    ev_a.reset(fresh_ev.release());
                    brush_a.reset(fresh_brush.release());
                    pen_a.reset(fresh_pen.release());
                    font_a.reset(fresh_font.release());
                    menu_a.reset(fresh_menu.release());
                    icon_a.reset(fresh_icon.release());
                    mem_a.reset(fresh_mem.release());
                    break;
            }

            if (i % std::size_t{32} == 0u) {
                const LSTATUS status = ::RegOpenKeyExW(
                    HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion",
                    0, KEY_READ, reg_key.put());
                CHECK_EQ(status, static_cast<LSTATUS>(ERROR_SUCCESS));
                CHECK(static_cast<bool>(reg_key));
            }

            CHECK(::SetEvent(ev_a.get()) != FALSE);
            CHECK_EQ(::GetObjectType(brush_a.get()), static_cast<DWORD>(OBJ_BRUSH));
            CHECK_EQ(::GetObjectType(pen_a.get()), static_cast<DWORD>(OBJ_PEN));
            CHECK_EQ(::GetObjectType(font_a.get()), static_cast<DWORD>(OBJ_FONT));
            CHECK(::IsMenu(menu_a.get()) != FALSE);
            CHECK(static_cast<bool>(icon_a));
            CHECK(static_cast<bool>(mem_a));
        }
    }

    ::GdiFlush();
    const DWORD post_gdi = ::GetGuiResources(process, GR_GDIOBJECTS);
    const DWORD post_user = ::GetGuiResources(process, GR_USEROBJECTS);
    DWORD post_handles = 0;
    REQUIRE(::GetProcessHandleCount(process, &post_handles) != FALSE);

    CHECK_EQ(post_gdi, base_gdi);
    CHECK_EQ(post_user, base_user);
    CHECK(post_handles <= base_handles + DWORD{8});
}

TEST(Utf8Win32, ScalarBoundariesAllNulNullPtrEmptyAndPostNulInvalidSequences) {
    // Default-constructed null-pointer empty views succeed with empty strings.
    const auto empty_wide = utf8_to_wide(std::string_view{});
    REQUIRE(empty_wide.has_value());
    CHECK(empty_wide->empty());

    const auto empty_utf8 = wide_to_utf8(std::wstring_view{});
    REQUIRE(empty_utf8.has_value());
    CHECK(empty_utf8->empty());

    // Lone and all-NUL views preserve exact lengths and zero code units.
    const std::string_view one_nul("\0", 1);
    const auto wide_one_nul = utf8_to_wide(one_nul);
    REQUIRE(wide_one_nul.has_value());
    CHECK_EQ(wide_one_nul->size(), std::size_t{1});
    CHECK((*wide_one_nul)[0] == L'\0');
    const auto back_one_nul = wide_to_utf8(*wide_one_nul);
    REQUIRE(back_one_nul.has_value());
    CHECK(std::string_view(*back_one_nul) == one_nul);

    const std::string_view three_nul("\0\0\0", 3);
    const auto wide_three_nul = utf8_to_wide(three_nul);
    REQUIRE(wide_three_nul.has_value());
    CHECK_EQ(wide_three_nul->size(), std::size_t{3});
    CHECK(*wide_three_nul == std::wstring(3, L'\0'));
    const auto back_three_nul = wide_to_utf8(*wide_three_nul);
    REQUIRE(back_three_nul.has_value());
    CHECK(std::string_view(*back_three_nul) == three_nul);

    // Exact Unicode scalar-value encoding boundary table.
    struct ScalarEdge {
        std::string_view utf8;
        std::size_t wide_len;
        wchar_t u0;
        wchar_t u1;
    };
    const std::array<ScalarEdge, 9> kEdges = {{
        {"\x7F", 1, static_cast<wchar_t>(0x007F), L'\0'},
        {"\xC2\x80", 1, static_cast<wchar_t>(0x0080), L'\0'},
        {"\xDF\xBF", 1, static_cast<wchar_t>(0x07FF), L'\0'},
        {"\xE0\xA0\x80", 1, static_cast<wchar_t>(0x0800), L'\0'},
        {"\xED\x9F\xBF", 1, static_cast<wchar_t>(0xD7FF), L'\0'},
        {"\xEE\x80\x80", 1, static_cast<wchar_t>(0xE000), L'\0'},
        {"\xEF\xBF\xBF", 1, static_cast<wchar_t>(0xFFFF), L'\0'},
        {"\xF0\x90\x80\x80", 2, static_cast<wchar_t>(0xD800), static_cast<wchar_t>(0xDC00)},
        {"\xF4\x8F\xBF\xBF", 2, static_cast<wchar_t>(0xDBFF), static_cast<wchar_t>(0xDFFF)},
    }};
    for (const auto& edge : kEdges) {
        const auto wide = utf8_to_wide(edge.utf8);
        REQUIRE(wide.has_value());
        CHECK_EQ(wide->size(), edge.wide_len);
        CHECK((*wide)[0] == edge.u0);
        if (edge.wide_len == 2u) {
            CHECK((*wide)[1] == edge.u1);
        }
        const auto roundtrip = wide_to_utf8(*wide);
        REQUIRE(roundtrip.has_value());
        CHECK(std::string_view(*roundtrip) == edge.utf8);
    }

    // Invalid UTF-8 sequences (including post-NUL bytes) must return std::nullopt.
    const std::array<std::string_view, 9> kInvalidUtf8 = {{
        {"\xC1\xBF", 2},
        {"\xE0\x9F\xBF", 3},
        {"\xF0\x8F\xBF\xBF", 4},
        {"\xF4\x90\x80\x80", 4},
        {"\xF8\x88\x80\x80\x80", 5},
        {"\xFE", 1},
        {"\xF0\x90\x80", 3},
        {"ok\0\xFF", 4},
        {"ok\0\xED\xA0\x80", 6},
    }};
    for (const std::string_view bad : kInvalidUtf8) {
        CHECK(!utf8_to_wide(bad).has_value());
    }

    // Invalid UTF-16 sequences (including post-NUL lone surrogates) must return std::nullopt.
    const std::vector<std::wstring> kInvalidWide = {
        {static_cast<wchar_t>(0xDBFF)},
        {static_cast<wchar_t>(0xDFFF)},
        {static_cast<wchar_t>(0xD800), static_cast<wchar_t>(0xD800)},
        {static_cast<wchar_t>(0xDC00), static_cast<wchar_t>(0xDC00)},
        {static_cast<wchar_t>(0xD800), static_cast<wchar_t>(0xDBFF)},
        {L'o', L'k', L'\0', static_cast<wchar_t>(0xD800)},
        {L'o', L'k', L'\0', static_cast<wchar_t>(0xDC00)},
    };
    for (const auto& bad : kInvalidWide) {
        CHECK(!wide_to_utf8(std::wstring_view(bad)).has_value());
    }
}

TEST(Utf8Win32, PowerOfTwoBufferBoundariesNonNullTerminatedSlicesAndSeededRoundTrip) {
    // Phase A: power-of-two +/- 1 lengths with non-null-terminated invalid trailing sentinels.
    constexpr std::array<std::size_t, 9> kLengths = {
        255u, 256u, 257u, 4095u, 4096u, 4097u, 65535u, 65536u, 65537u
    };
    constexpr std::string_view kCjkUtf8("\xE4\xB8\xAD", 3);       // U+4E2D
    constexpr wchar_t kCjkWide = static_cast<wchar_t>(0x4E2D);
    constexpr std::string_view kEmojiUtf8("\xF0\x9F\x93\x8C", 4); // U+1F4CC
    constexpr wchar_t kEmojiHigh = static_cast<wchar_t>(0xD83D);
    constexpr wchar_t kEmojiLow = static_cast<wchar_t>(0xDCCC);
    constexpr wchar_t kLoneHigh = static_cast<wchar_t>(0xD800);

    for (const std::size_t len : kLengths) {
        // (i) Repeated 3-byte BMP CJK with trailing invalid sentinels past each slice.
        {
            std::string u8;
            u8.reserve(len * 3u + 1u);
            std::wstring expected_w(len, kCjkWide);
            for (std::size_t i = 0; i < len; ++i) {
                u8.append(kCjkUtf8);
            }
            const std::size_t u8_len = u8.size();
            u8.push_back('\xFF');

            std::wstring wbuf = expected_w;
            wbuf.push_back(kLoneHigh);

            const std::string_view u8_slice(u8.data(), u8_len);
            const auto wide = utf8_to_wide(u8_slice);
            REQUIRE(wide.has_value());
            CHECK_EQ(wide->size(), len);
            CHECK(*wide == expected_w);

            const auto utf8_back = wide_to_utf8(std::wstring_view(wbuf.data(), len));
            REQUIRE(utf8_back.has_value());
            CHECK_EQ(utf8_back->size(), len * std::size_t{3});
            CHECK(std::string_view(*utf8_back) == u8_slice);
        }

        // (ii) Repeated 4-byte emoji with trailing invalid byte past slice.
        {
            std::string u8;
            u8.reserve(len * 4u + 1u);
            std::wstring expected_w;
            expected_w.reserve(len * 2u + 1u);
            for (std::size_t i = 0; i < len; ++i) {
                u8.append(kEmojiUtf8);
                expected_w.push_back(kEmojiHigh);
                expected_w.push_back(kEmojiLow);
            }
            const std::size_t u8_len = u8.size();
            u8.push_back('\xFF');

            const std::string_view u8_slice(u8.data(), u8_len);
            const auto wide = utf8_to_wide(u8_slice);
            REQUIRE(wide.has_value());
            CHECK_EQ(wide->size(), len * std::size_t{2});
            CHECK(*wide == expected_w);

            const auto utf8_back = wide_to_utf8(*wide);
            REQUIRE(utf8_back.has_value());
            CHECK_EQ(utf8_back->size(), len * std::size_t{4});
            CHECK(std::string_view(*utf8_back) == u8_slice);
        }

        // (iii) Mixed ASCII/CJK/emoji with embedded NUL at 0, mid, and last + trailing sentinel.
        {
            std::string u8;
            u8.reserve(len * 4u + 1u);
            std::wstring expected_w;
            expected_w.reserve(len * 2u + 1u);
            const std::size_t mid = len / 2u;
            const std::size_t last = len - 1u;

            for (std::size_t i = 0; i < len; ++i) {
                if (i == 0u || i == mid || i == last) {
                    append_utf8(u8, 0x0000u);
                    append_utf16(expected_w, 0x0000u);
                } else if (i % 3u == 0u) {
                    const std::uint32_t ascii = static_cast<std::uint32_t>('A' + (i % 26u));
                    append_utf8(u8, ascii);
                    append_utf16(expected_w, ascii);
                } else if (i % 3u == 1u) {
                    append_utf8(u8, 0x4E2Du);
                    append_utf16(expected_w, 0x4E2Du);
                } else {
                    append_utf8(u8, 0x1F4CCu);
                    append_utf16(expected_w, 0x1F4CCu);
                }
            }
            const std::size_t u8_len = u8.size();
            const std::size_t w_len = expected_w.size();
            u8.push_back('\xFF');
            expected_w.push_back(kLoneHigh);

            const std::string_view u8_slice(u8.data(), u8_len);
            const std::wstring_view w_slice(expected_w.data(), w_len);

            const auto wide = utf8_to_wide(u8_slice);
            REQUIRE(wide.has_value());
            CHECK_EQ(wide->size(), w_len);
            CHECK(*wide == w_slice);

            const auto utf8_back = wide_to_utf8(*wide);
            REQUIRE(utf8_back.has_value());
            CHECK_EQ(utf8_back->size(), u8_len);
            CHECK(std::string_view(*utf8_back) == u8_slice);
        }
    }

    // Phase B: 500 seeded valid Unicode strings mixing edge scalars and random scalars.
    std::mt19937_64 rng(0x55544638424F554EULL);
    constexpr std::array<std::uint32_t, 11> kEdgeScalars = {
        0x0000u, 0x007Fu, 0x0080u, 0x07FFu, 0x0800u, 0xD7FFu,
        0xE000u, 0xFFFDu, 0xFFFFu, 0x10000u, 0x10FFFFu
    };

    for (std::size_t trial = 0; trial < std::size_t{500}; ++trial) {
        const std::size_t len = std::size_t{1} + static_cast<std::size_t>(rng() % 257u);
        std::string u8;
        u8.reserve(len * 4u);
        std::wstring w_ref;
        w_ref.reserve(len * 2u);

        for (std::size_t i = 0; i < len; ++i) {
            const std::uint32_t cp = (rng() % 4u == 0u)
                ? kEdgeScalars[static_cast<std::size_t>(rng() % kEdgeScalars.size())]
                : next_valid_scalar(rng);
            append_utf8(u8, cp);
            append_utf16(w_ref, cp);
        }

        const auto pass1_w = utf8_to_wide(u8);
        REQUIRE(pass1_w.has_value());
        const auto pass1_u8 = wide_to_utf8(*pass1_w);
        REQUIRE(pass1_u8.has_value());

        const auto pass2_u8 = wide_to_utf8(w_ref);
        REQUIRE(pass2_u8.has_value());
        const auto pass2_w = utf8_to_wide(*pass2_u8);
        REQUIRE(pass2_w.has_value());

        CHECK(*pass1_w == w_ref);
        CHECK(*pass1_u8 == u8);
        CHECK(*pass2_u8 == u8);
        CHECK(*pass2_w == w_ref);
        CHECK(*pass1_w == *pass2_w);
        CHECK(*pass1_u8 == *pass2_u8);
    }
}

TEST(Win32Handles, UniqueMemoryDcLifecycleAndGdiObjectTraitsAllowlist) {
    // Compile-time GdiObjectTraits allowlist verification.
    static_assert(pin_notes::platform::is_delete_object_handle_v<HBRUSH>);
    static_assert(pin_notes::platform::is_delete_object_handle_v<HPEN>);
    static_assert(pin_notes::platform::is_delete_object_handle_v<HFONT>);
    static_assert(pin_notes::platform::is_delete_object_handle_v<HBITMAP>);
    static_assert(pin_notes::platform::is_delete_object_handle_v<HRGN>);
    static_assert(pin_notes::platform::is_delete_object_handle_v<HPALETTE>);
    static_assert(pin_notes::platform::is_delete_object_handle_v<HGDIOBJ>);

    static_assert(!pin_notes::platform::is_delete_object_handle_v<HDC>);
    static_assert(!pin_notes::platform::is_delete_object_handle_v<HWND>);
    static_assert(!pin_notes::platform::is_delete_object_handle_v<HICON>);
    static_assert(!pin_notes::platform::is_delete_object_handle_v<int*>);

    static_assert(!std::is_copy_constructible_v<pin_notes::platform::UniqueMemoryDc>);
    static_assert(!std::is_copy_assignable_v<pin_notes::platform::UniqueMemoryDc>);
    static_assert(std::is_move_constructible_v<pin_notes::platform::UniqueMemoryDc>);
    static_assert(std::is_move_assignable_v<pin_notes::platform::UniqueMemoryDc>);

    using pin_notes::platform::UniqueMemoryDc;

    // Warm up one memory DC lifecycle before snapshotting GR_GDIOBJECTS.
    {
        UniqueMemoryDc warm{::CreateCompatibleDC(nullptr)};
        REQUIRE(static_cast<bool>(warm));
    }
    ::GdiFlush();
    const HANDLE process = ::GetCurrentProcess();
    const DWORD base_gdi = ::GetGuiResources(process, GR_GDIOBJECTS);

    {
        UniqueMemoryDc empty{};
        CHECK(!static_cast<bool>(empty));
        CHECK(empty.get() == nullptr);

        HDC raw1 = ::CreateCompatibleDC(nullptr);
        REQUIRE(raw1 != nullptr);
        UniqueMemoryDc dc1{raw1};
        CHECK(static_cast<bool>(dc1));
        CHECK(dc1.get() == raw1);
        CHECK_EQ(::GetObjectType(dc1.get()), static_cast<DWORD>(OBJ_MEMDC));

        // Self-move and self-reset preserve ownership.
        UniqueMemoryDc& alias = dc1;
        dc1 = std::move(alias);
        CHECK(dc1.get() == raw1);
        dc1.reset(raw1);
        CHECK(dc1.get() == raw1);

        // Move construct and move assign onto occupied wrapper destroys prior DC.
        UniqueMemoryDc dc2{std::move(dc1)};
        CHECK(!static_cast<bool>(dc1));
        CHECK(dc2.get() == raw1);

        UniqueMemoryDc dc3{::CreateCompatibleDC(nullptr)};
        REQUIRE(static_cast<bool>(dc3));
        dc3 = std::move(dc2);
        CHECK(!static_cast<bool>(dc2));
        CHECK(dc3.get() == raw1);

        // put() resets prior DC and receives a new one cleanly.
        *dc3.put() = ::CreateCompatibleDC(nullptr);
        REQUIRE(static_cast<bool>(dc3));
        CHECK_EQ(::GetObjectType(dc3.get()), static_cast<DWORD>(OBJ_MEMDC));

        // release() transfers ownership cleanly back to a new wrapper.
        HDC released = dc3.release();
        CHECK(!static_cast<bool>(dc3));
        REQUIRE(released != nullptr);
        UniqueMemoryDc reowned{released};
        CHECK(reowned.get() == released);
    }

    ::GdiFlush();
    const DWORD post_gdi = ::GetGuiResources(process, GR_GDIOBJECTS);
    CHECK_EQ(post_gdi, base_gdi);
}
