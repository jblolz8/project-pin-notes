#include "TestFramework.hpp"
#include "PlatformTestHelpers.hpp"
#include "NoteEditorTestHelpers.hpp"

#include "core/LayoutModel.hpp"
#include "core/NoteTypes.hpp"
#include "core/SessionPersistence.hpp"
#include "platform/Utf8Win32.hpp"
#include "platform/Win32Handles.hpp"
#include "ui/AppCoordinator.hpp"
#include "ui/MainWindow.hpp"
#include "ui/PopOutWindow.hpp"
#include "ui/Theme.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {

struct InMemorySessionStore {
    std::unordered_map<std::string, std::string> files;
    std::size_t manifest_write_count = 0;

    pin_notes::core::SessionIO make_io() {
        pin_notes::core::SessionIO io{};
        io.read_bytes = [this](std::string_view rel_path) -> std::optional<std::string> {
            const auto it = files.find(std::string(rel_path));
            if (it == files.end()) {
                return std::nullopt;
            }
            return it->second;
        };
        io.write_atomic = [this](std::string_view rel_path, std::string_view bytes) -> bool {
            files[std::string(rel_path)] = std::string(bytes);
            if (rel_path == pin_notes::core::kSessionManifestRelPath) {
                ++manifest_write_count;
            }
            return true;
        };
        io.remove = [this](std::string_view rel_path) -> bool {
            files.erase(std::string(rel_path));
            return true;
        };
        return io;
    }
};

// RAII top-down 32bpp BGRA caller DIB + memory DC for deterministic offscreen PopOutWindow paints.
class ScopedCallerDib {
public:
    ScopedCallerDib(int width, int height) noexcept : width_(width), height_(height) {
        if (width <= 0 || height <= 0) {
            return;
        }
        HDC screen_dc = ::GetDC(nullptr);
        dc_.reset(::CreateCompatibleDC(screen_dc));

        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = width;
        bmi.bmiHeader.biHeight = -height;  // Top-down 32bpp BGRA
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;

        void* raw_bits = nullptr;
        if (dc_) {
            dib_.reset(::CreateDIBSection(screen_dc, &bmi, DIB_RGB_COLORS, &raw_bits, nullptr, 0));
        }
        if (screen_dc != nullptr) {
            ::ReleaseDC(nullptr, screen_dc);
        }

        if (dc_ && dib_ && raw_bits != nullptr) {
            HGDIOBJ prev = ::SelectObject(dc_.get(), dib_.get());
            if (prev != nullptr && prev != HGDI_ERROR) {
                old_bmp_ = prev;
                bits_ = static_cast<std::uint8_t*>(raw_bits);
            } else {
                dib_.reset();
            }
        } else {
            dib_.reset();
        }
    }

    ~ScopedCallerDib() noexcept {
        if (dc_ && old_bmp_ != nullptr) {
            ::SelectObject(dc_.get(), old_bmp_);
            old_bmp_ = nullptr;
        }
        dib_.reset();
        dc_.reset();
    }

    ScopedCallerDib(const ScopedCallerDib&) = delete;
    ScopedCallerDib& operator=(const ScopedCallerDib&) = delete;
    ScopedCallerDib(ScopedCallerDib&&) = delete;
    ScopedCallerDib& operator=(ScopedCallerDib&&) = delete;

    bool valid() const noexcept { return dc_ && dib_ && bits_ != nullptr; }
    HDC dc() const noexcept { return dc_.get(); }
    std::uint8_t* bits() const noexcept { return bits_; }
    std::size_t byte_size() const noexcept {
        return static_cast<std::size_t>(width_) * static_cast<std::size_t>(height_) * 4u;
    }

    void clear() noexcept {
        if (bits_ != nullptr) {
            std::memset(bits_, 0, byte_size());
        }
    }

private:
    int width_ = 0;
    int height_ = 0;
    pin_notes::platform::UniqueMemoryDc dc_{};
    pin_notes::platform::UniqueGdiObject<HBITMAP> dib_{};
    HGDIOBJ old_bmp_ = nullptr;
    std::uint8_t* bits_ = nullptr;
};

pin_notes::ui::CoordinatorServices make_sandboxed_services(InMemorySessionStore& store) {
    pin_notes::ui::CoordinatorServices svc{};
    svc.session_io = store.make_io();
    svc.enable_tray = false;
    svc.enable_file_watcher = false;
    svc.is_startup_enabled = []() { return false; };
    svc.set_startup_enabled = [](bool, std::wstring_view) { return false; };
    svc.get_exe_path = []() { return std::wstring{}; };
    svc.show_message_box = [](HWND, std::wstring_view, std::wstring_view, UINT) {};
    svc.open_hyperlink = [](std::string_view) { return false; };
    svc.now_ms = []() -> std::uint64_t { return 1000u; };
    return svc;
}

bool paint_and_check_nonzero(pin_notes::ui::PopOutWindow& win,
                             HDC mem_dc,
                             std::uint8_t* bits,
                             int dib_w,
                             int dib_h,
                             int w,
                             int h) {
    if (mem_dc == nullptr || bits == nullptr || dib_w <= 0 || dib_h <= 0 || w <= 0 || h <= 0) {
        return false;
    }
    std::memset(bits, 0,
                static_cast<std::size_t>(dib_w) * static_cast<std::size_t>(dib_h) * 4u);
    win.paint_to_dc(mem_dc);

    const int check_w = std::min(w, dib_w);
    const int check_h = std::min(h, dib_h);
    const int title_limit_y = std::min(check_h, 24);
    const int mid_x0 = check_w / 3;
    const int mid_x1 = (check_w * 3) / 4;
    const int mid_y0 = std::min(check_h, 48);
    const int mid_y1 = std::max(mid_y0, check_h - 16);

    bool title_nonzero = false;
    bool content_nonzero = false;
    bool middle_nonzero = false;

    auto is_rgb_nonzero = [&](int x, int y) noexcept -> bool {
        const std::size_t offset =
            (static_cast<std::size_t>(y) * static_cast<std::size_t>(dib_w) +
             static_cast<std::size_t>(x)) *
            4u;
        return (bits[offset] | bits[offset + 1u] | bits[offset + 2u]) != 0u;
    };

    for (int y = 0; y < title_limit_y; y += 16) {
        for (int x = 0; x < check_w; x += 16) {
            if (is_rgb_nonzero(x, y)) {
                title_nonzero = true;
            }
        }
    }

    for (int y = 24; y < check_h; y += 16) {
        for (int x = 0; x < check_w; x += 16) {
            if (is_rgb_nonzero(x, y)) {
                content_nonzero = true;
                if (x >= mid_x0 && x < mid_x1 && y >= mid_y0 && y < mid_y1) {
                    middle_nonzero = true;
                }
            }
        }
    }

    return title_nonzero && content_nonzero && middle_nonzero;
}

pin_notes::ui::PopOutDialogHooks make_shortcut_key_hooks(bool ctrl, bool shift, bool alt = false) {
    pin_notes::ui::PopOutDialogHooks hooks{};
    hooks.get_key_state = [ctrl, shift, alt](int vk) -> SHORT {
        constexpr SHORT kDown = static_cast<SHORT>(-32768);
        if (vk == VK_CONTROL && ctrl) {
            return kDown;
        }
        if (vk == VK_SHIFT && shift) {
            return kDown;
        }
        if (vk == VK_MENU && alt) {
            return kDown;
        }
        return 0;
    };
    return hooks;
}

std::wstring read_window_text_wide(HWND hwnd) {
    if (hwnd == nullptr || ::IsWindow(hwnd) == FALSE) {
        return {};
    }
    const int len = ::GetWindowTextLengthW(hwnd);
    if (len <= 0) {
        return {};
    }
    std::wstring buf(static_cast<std::size_t>(len) + 1u, L'\0');
    const int copied = ::GetWindowTextW(hwnd, buf.data(), len + 1);
    if (copied <= 0) {
        return {};
    }
    buf.resize(static_cast<std::size_t>(copied));
    return buf;
}

std::string wide_to_utf8_or_empty(const std::wstring& wide) {
    const auto conv = pin_notes::platform::wide_to_utf8(wide);
    return conv.has_value() ? *conv : std::string{};
}

std::vector<pin_notes::core::NoteId> snapshot_popout_ids(
    const std::vector<pin_notes::core::PopOutWindowState>& states) {
    std::vector<pin_notes::core::NoteId> ids;
    ids.reserve(states.size());
    for (const auto& s : states) {
        ids.push_back(s.note_id);
    }
    return ids;
}

bool popout_states_equal(const pin_notes::core::PopOutWindowState& a,
                         const pin_notes::core::PopOutWindowState& b) noexcept {
    return a.note_id == b.note_id && a.layer == b.layer && a.bounds == b.bounds &&
           a.chapters_collapsed == b.chapters_collapsed;
}

bool popout_vectors_equal(const std::vector<pin_notes::core::PopOutWindowState>& a,
                          const std::vector<pin_notes::core::PopOutWindowState>& b) noexcept {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (!popout_states_equal(a[i], b[i])) {
            return false;
        }
    }
    return true;
}

}  // namespace

TEST(Slice35_Scale, PopOutWindow_DibAlignmentHysteresisAndDpiSweep_BitIdenticalAndZeroGdiLeak) {
    // Part A: pure DIP threshold checks for Pop-Out Chapters Panel visibility.
    // Restored outer inset is 4 DIP per side (8 DIP total) -> 510 - 8 = 502 (< 503), 511 - 8 = 503.
    const pin_notes::core::PopOutWindowLayout rest_510 = pin_notes::ui::compute_win98_popout_layout(
        pin_notes::core::SizeDip{510.0f, 384.0f}, pin_notes::core::NoteFormat::Markdown,
        pin_notes::core::ChaptersVisibility::Expanded, false);
    const pin_notes::core::PopOutWindowLayout rest_511 = pin_notes::ui::compute_win98_popout_layout(
        pin_notes::core::SizeDip{511.0f, 384.0f}, pin_notes::core::NoteFormat::Markdown,
        pin_notes::core::ChaptersVisibility::Expanded, false);
    const pin_notes::core::PopOutWindowLayout rest_512 = pin_notes::ui::compute_win98_popout_layout(
        pin_notes::core::SizeDip{512.0f, 384.0f}, pin_notes::core::NoteFormat::Markdown,
        pin_notes::core::ChaptersVisibility::Expanded, false);
    CHECK_EQ(rest_510.show_chapters_panel, false);
    CHECK_EQ(rest_511.show_chapters_panel, true);
    CHECK_EQ(rest_512.show_chapters_panel, true);

    const pin_notes::core::PopOutWindowLayout max_502 = pin_notes::ui::compute_win98_popout_layout(
        pin_notes::core::SizeDip{502.0f, 384.0f}, pin_notes::core::NoteFormat::Markdown,
        pin_notes::core::ChaptersVisibility::Expanded, true);
    const pin_notes::core::PopOutWindowLayout max_503 = pin_notes::ui::compute_win98_popout_layout(
        pin_notes::core::SizeDip{503.0f, 384.0f}, pin_notes::core::NoteFormat::Markdown,
        pin_notes::core::ChaptersVisibility::Expanded, true);
    CHECK_EQ(max_502.show_chapters_panel, false);
    CHECK_EQ(max_503.show_chapters_panel, true);

    // Part B: 128px DIB alignment, 256px shrink hysteresis, and DPI sweep on a hidden Pop-Out.
    InMemorySessionStore session_store;
    pin_notes::ui::AppCoordinator coord(make_sandboxed_services(session_store));
    REQUIRE(coord.init_graphics());

    const pin_notes::core::NoteId note_id = coord.create_temporary_note();
    REQUIRE(note_id != pin_notes::core::kInvalidNoteId);
    const std::string body =
        "# H1\r\n"
        "## H2\r\n"
        "- [ ] Item\r\n"
        "[Link](https://example.com)\r\n";
    REQUIRE(coord.edit_note_body(note_id, body) > 0u);

    constexpr int kDibW = 896;
    constexpr int kDibH = 512;
    ScopedCallerDib dib(kDibW, kDibH);
    REQUIRE(dib.valid());

    pin_notes::ui::PopOutWindow* pop = coord.open_or_focus_popout(note_id, nullptr, false);
    REQUIRE(pop != nullptr);
    REQUIRE(pop->hwnd() != nullptr);

    // Warm up one-time Direct2D/RICHEDIT50W/GDI caches before sampling baseline.
    CHECK(paint_and_check_nonzero(*pop, dib.dc(), dib.bits(), kDibW, kDibH, 520, 480));
    CHECK(pop->handle_shortcut('E', true, false));
    CHECK(pop->handle_shortcut('E', true, false));
    CHECK(pop->handle_shortcut(VK_OEM_5, true, false));
    CHECK(pop->handle_shortcut(VK_OEM_5, true, false));
    CHECK(paint_and_check_nonzero(*pop, dib.dc(), dib.bits(), kDibW, kDibH, 520, 480));

    struct SizePair {
        int w;
        int h;
    };
    constexpr std::array<SizePair, 13> kSeamSizes = {{
        {300, 220}, {511, 383}, {512, 384}, {513, 384}, {514, 385},
        {639, 384}, {640, 384}, {641, 384}, {768, 384}, {769, 384},
        {513, 384}, {512, 384}, {300, 220},
    }};

    // Run Round 1 (warms per-DPI GDI/Direct2D/Msftedit caches) then Round 2 (must leak 0 GDI handles).
    DWORD gdi_after_r1 = 0;
    for (int round = 0; round < 2; ++round) {
        for (const SizePair& sz : kSeamSizes) {
            ::SetWindowPos(pop->hwnd(), nullptr, 0, 0, sz.w, sz.h,
                           SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
            CHECK(paint_and_check_nonzero(*pop, dib.dc(), dib.bits(), kDibW, kDibH, sz.w, sz.h));
            ::SendMessageW(pop->hwnd(), WM_EXITSIZEMOVE, 0, 0);
        }

        constexpr std::array<UINT, 6> kDpis = {96u, 120u, 144u, 168u, 192u, 96u};
        for (UINT dpi : kDpis) {
            RECT suggested_rc{100, 100, 100 + 513, 100 + 384};
            ::SendMessageW(pop->hwnd(), WM_DPICHANGED,
                           MAKEWPARAM(static_cast<WORD>(dpi), static_cast<WORD>(dpi)),
                           reinterpret_cast<LPARAM>(&suggested_rc));
            CHECK(paint_and_check_nonzero(*pop, dib.dc(), dib.bits(), kDibW, kDibH, 513, 384));
        }

        if (round == 0) {
            ::SetWindowPos(pop->hwnd(), nullptr, 0, 0, 513, 384,
                           SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
            CHECK(paint_and_check_nonzero(*pop, dib.dc(), dib.bits(), kDibW, kDibH, 513, 384));
            gdi_after_r1 = ::GetGuiResources(::GetCurrentProcess(), GR_GDIOBJECTS);
        }
    }

    // Assert: narrow auto-collapses never mutate user chapters_collapsed preference; consecutive
    // frames at 513x384 are bit-identical and Round 2 leaks zero GDI handles relative to Round 1.
    ::SetWindowPos(pop->hwnd(), nullptr, 0, 0, 513, 384,
                   SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    CHECK(paint_and_check_nonzero(*pop, dib.dc(), dib.bits(), kDibW, kDibH, 513, 384));
    std::vector<std::uint8_t> frame_a(dib.bits(), dib.bits() + dib.byte_size());

    CHECK(paint_and_check_nonzero(*pop, dib.dc(), dib.bits(), kDibW, kDibH, 513, 384));
    std::vector<std::uint8_t> frame_b(dib.bits(), dib.bits() + dib.byte_size());

    CHECK(frame_a == frame_b);
    CHECK_EQ(pop->capture_window_state().chapters_collapsed, false);

    const DWORD gdi_after = ::GetGuiResources(::GetCurrentProcess(), GR_GDIOBJECTS);
    if (gdi_after > gdi_after_r1) {
        CHECK_EQ(gdi_after, gdi_after_r1);
    }

    coord.close_all_popouts();
}

TEST(Slice35_Scale, AppCoordinator_PopOutFanOut12AndMixedCloseChurn_PreservesOrderAndZeroHandleLeak) {
    // Arrange: 8 Opened files (4 .md, 4 .txt) + 4 Temp Notes (12 fan-out notes) + 1 keeper Temp Note.
    pin_notes::test_platform::ScopedTempDir temp_root(L"S35_FanOut");
    REQUIRE(temp_root.valid());

    InMemorySessionStore session_store;
    pin_notes::ui::AppCoordinator coord(make_sandboxed_services(session_store));
    REQUIRE(coord.init_graphics());

    std::vector<pin_notes::core::NoteId> opened_ids;
    opened_ids.reserve(8u);
    for (int i = 0; i < 8; ++i) {
        const std::wstring ext = (i < 4) ? L".md" : L".txt";
        const std::wstring file_path =
            temp_root.path() + L"\\opened_" + std::to_wstring(i) + ext;
        const std::string content =
            "# Opened " + std::to_string(i) + "\r\nBody line " + std::to_string(i) + ".\r\n";
        REQUIRE(pin_notes::test_platform::write_file_bytes(file_path, content));
        const pin_notes::ui::OpenFileOutcome outcome = coord.open_file_from_wide_path(file_path);
        REQUIRE(outcome.status == pin_notes::ui::OpenFileStatus::Ok);
        opened_ids.push_back(outcome.note_id);
    }

    std::vector<pin_notes::core::NoteId> temp_ids;
    temp_ids.reserve(4u);
    for (int i = 0; i < 4; ++i) {
        const pin_notes::core::NoteId id = coord.create_temporary_note();
        REQUIRE(id != pin_notes::core::kInvalidNoteId);
        const std::string content =
            "# Temp " + std::to_string(i) + "\r\n- [ ] Task " + std::to_string(i) + "\r\n";
        REQUIRE(coord.edit_note_body(id, content) > 0u);
        temp_ids.push_back(id);
    }

    const pin_notes::core::NoteId keeper_id = coord.create_temporary_note();
    REQUIRE(keeper_id != pin_notes::core::kInvalidNoteId);
    REQUIRE(coord.edit_note_body(keeper_id, "# Keeper\r\nSurviving note.\r\n") > 0u);

    std::vector<pin_notes::core::NoteId> fanout_ids;
    fanout_ids.reserve(12u);
    fanout_ids.insert(fanout_ids.end(), opened_ids.begin(), opened_ids.end());
    fanout_ids.insert(fanout_ids.end(), temp_ids.begin(), temp_ids.end());
    REQUIRE(fanout_ids.size() == 12u);

    pin_notes::ui::MainWindow mw(coord);
    REQUIRE(mw.create(nullptr, 0, false));
    REQUIRE(mw.hwnd() != nullptr);

    ScopedCallerDib dib(520, 480);
    REQUIRE(dib.valid());

    // Warm up 2 Pop-Outs (keeper + opened note 0) before recording GDI/USER handle baselines.
    const std::array<pin_notes::core::NoteId, 2> warmup_ids = {keeper_id, fanout_ids[0]};
    for (pin_notes::core::NoteId id : warmup_ids) {
        pin_notes::ui::PopOutWindow* warm = coord.open_or_focus_popout(id, nullptr, false);
        REQUIRE(warm != nullptr);
        REQUIRE(warm->hwnd() != nullptr);
        dib.clear();
        warm->paint_to_dc(dib.dc());
        CHECK(warm->handle_shortcut('E', true, false));
        CHECK(warm->handle_shortcut('E', true, false));
        ::SendMessageW(warm->hwnd(), WM_CLOSE, 0, 0);
        coord.reap_retired_popouts();
    }

    // Act 1: open all 12 Pop-Outs and paint each once so dc_rt_ + back_dib_ are allocated on all 12.
    for (pin_notes::core::NoteId id : fanout_ids) {
        pin_notes::ui::PopOutWindow* pop = coord.open_or_focus_popout(id, nullptr, false);
        REQUIRE(pop != nullptr);
        REQUIRE(pop->hwnd() != nullptr);
        dib.clear();
        pop->paint_to_dc(dib.dc());
    }
    CHECK_EQ(coord.popout_count(), std::size_t{12});

    std::vector<pin_notes::core::NoteId> expected_order = fanout_ids;
    const std::size_t writes_before_refocus = session_store.manifest_write_count;
    pin_notes::ui::PopOutWindow* refocused =
        coord.open_or_focus_popout(fanout_ids[5], nullptr, false);
    CHECK(refocused != nullptr);
    CHECK_EQ(session_store.manifest_write_count - writes_before_refocus, std::size_t{0});
    CHECK(snapshot_popout_ids(coord.build_session_snapshot().popouts) == expected_order);

    // Act 2: shuffle close sequence and tear down via all 4 close paths.
    enum class CloseKind {
        CtrlW,
        WmClose,
        DeleteTemp,
        CloseOpened,
    };
    struct CloseTask {
        pin_notes::core::NoteId id = pin_notes::core::kInvalidNoteId;
        CloseKind kind = CloseKind::WmClose;
    };

    std::vector<CloseTask> tasks;
    tasks.reserve(12u);
    tasks.push_back(CloseTask{temp_ids[0], CloseKind::DeleteTemp});
    tasks.push_back(CloseTask{temp_ids[1], CloseKind::DeleteTemp});
    tasks.push_back(CloseTask{opened_ids[0], CloseKind::CloseOpened});
    tasks.push_back(CloseTask{opened_ids[1], CloseKind::CloseOpened});
    tasks.push_back(CloseTask{temp_ids[2], CloseKind::CtrlW});
    tasks.push_back(CloseTask{temp_ids[3], CloseKind::CtrlW});
    tasks.push_back(CloseTask{opened_ids[2], CloseKind::CtrlW});
    tasks.push_back(CloseTask{opened_ids[3], CloseKind::CtrlW});
    tasks.push_back(CloseTask{opened_ids[4], CloseKind::WmClose});
    tasks.push_back(CloseTask{opened_ids[5], CloseKind::WmClose});
    tasks.push_back(CloseTask{opened_ids[6], CloseKind::WmClose});
    tasks.push_back(CloseTask{opened_ids[7], CloseKind::WmClose});
    REQUIRE(tasks.size() == 12u);

    std::mt19937 rng(1337u);
    std::shuffle(tasks.begin(), tasks.end(), rng);

    for (const CloseTask& task : tasks) {
        pin_notes::ui::PopOutWindow* pop = coord.find_popout(task.id);
        REQUIRE(pop != nullptr);
        REQUIRE(pop->hwnd() != nullptr);

        const std::size_t writes_before = session_store.manifest_write_count;
        switch (task.kind) {
            case CloseKind::CtrlW: {
                HWND editor_hwnd = pop->note_pane().editor_host().hwnd();
                REQUIRE(editor_hwnd != nullptr);
                pop->set_dialog_hooks(make_shortcut_key_hooks(true, false, false));
                MSG msg{};
                msg.hwnd = editor_hwnd;
                msg.message = WM_KEYDOWN;
                msg.wParam = 'W';
                msg.lParam = 0;
                CHECK(coord.translate_shortcut_message(msg));
                break;
            }
            case CloseKind::WmClose:
                ::SendMessageW(pop->hwnd(), WM_CLOSE, 0, 0);
                break;
            case CloseKind::DeleteTemp:
                CHECK(coord.delete_temporary_note(task.id));
                CHECK_EQ(session_store.manifest_write_count - writes_before, std::size_t{1});
                break;
            case CloseKind::CloseOpened:
                CHECK(coord.close_opened_note(task.id));
                CHECK_EQ(session_store.manifest_write_count - writes_before, std::size_t{1});
                break;
        }

        expected_order.erase(
            std::remove(expected_order.begin(), expected_order.end(), task.id),
            expected_order.end());
        CHECK_EQ(coord.popout_count(), expected_order.size());

        for (pin_notes::core::NoteId rem_id : expected_order) {
            pin_notes::ui::PopOutWindow* rem = coord.find_popout(rem_id);
            CHECK(rem != nullptr && rem->hwnd() != nullptr && ::IsWindow(rem->hwnd()) != FALSE);
        }
        CHECK(snapshot_popout_ids(coord.build_session_snapshot().popouts) == expected_order);
    }

    // Assert: zero live Pop-Outs, surviving keeper edits cleanly without resurrecting Pop-Outs,
    // and a second open/paint/close wave of remaining notes leaks zero additional GDI/USER handles.
    CHECK_EQ(coord.popout_count(), std::size_t{0});
    coord.reap_retired_popouts();
    CHECK(coord.edit_note_body(keeper_id, "Post-churn edit") > 0u);
    CHECK_EQ(coord.popout_count(), std::size_t{0});

    const DWORD gdi_after_wave1 = ::GetGuiResources(::GetCurrentProcess(), GR_GDIOBJECTS);
    const DWORD user_after_wave1 = ::GetGuiResources(::GetCurrentProcess(), GR_USEROBJECTS);

    // Wave 2: open and close 8 surviving notes (6 opened + 2 temp) to separate one-time OS/D2D
    // caches from real per-PopOut GDI/USER handle leaks.
    const std::array<pin_notes::core::NoteId, 8> wave2_ids = {
        opened_ids[2], opened_ids[3], opened_ids[4], opened_ids[5],
        opened_ids[6], opened_ids[7], temp_ids[2],   temp_ids[3],
    };
    for (pin_notes::core::NoteId id : wave2_ids) {
        pin_notes::ui::PopOutWindow* pop = coord.open_or_focus_popout(id, nullptr, false);
        REQUIRE(pop != nullptr && pop->hwnd() != nullptr);
        dib.clear();
        pop->paint_to_dc(dib.dc());
    }
    CHECK_EQ(coord.popout_count(), std::size_t{8});
    for (pin_notes::core::NoteId id : wave2_ids) {
        pin_notes::ui::PopOutWindow* pop = coord.find_popout(id);
        REQUIRE(pop != nullptr && pop->hwnd() != nullptr);
        ::SendMessageW(pop->hwnd(), WM_CLOSE, 0, 0);
    }
    coord.reap_retired_popouts();
    CHECK_EQ(coord.popout_count(), std::size_t{0});

    const DWORD gdi_after = ::GetGuiResources(::GetCurrentProcess(), GR_GDIOBJECTS);
    const DWORD user_after = ::GetGuiResources(::GetCurrentProcess(), GR_USEROBJECTS);
    if (gdi_after > gdi_after_wave1) {
        CHECK_EQ(gdi_after, gdi_after_wave1);
    }
    if (user_after > user_after_wave1) {
        CHECK_EQ(user_after, user_after_wave1);
    }

    mw.destroy();
}

TEST(Slice35_Scale, PopOutWindow_BidirectionalEditCheckboxAndLayerSoak_ZeroEchoAndZeroDirtyAccumulation) {
    // Arrange: one Opened .md note on disk bound to both MainWindow (AlwaysOnTop) and PopOut (Normal).
    pin_notes::test_platform::ScopedTempDir temp_root(L"S35_Soak");
    REQUIRE(temp_root.valid());
    const std::wstring docs_dir = temp_root.create_subdir(L"docs");
    REQUIRE(!docs_dir.empty());
    const std::wstring md_path = docs_dir + L"\\sync.md";
    REQUIRE(pin_notes::test_platform::write_file_bytes(md_path, "# H\r\n- [ ] Item\r\n"));

    InMemorySessionStore session_store;
    pin_notes::ui::AppCoordinator coord(make_sandboxed_services(session_store));
    REQUIRE(coord.init_graphics());

    const pin_notes::ui::OpenFileOutcome open_res = coord.open_file_from_wide_path(md_path);
    REQUIRE(open_res.status == pin_notes::ui::OpenFileStatus::Ok);
    const pin_notes::core::NoteId open_id = open_res.note_id;

    pin_notes::ui::MainWindow mw(coord);
    REQUIRE(mw.create(nullptr, 0, false));
    REQUIRE(mw.hwnd() != nullptr);
    mw.select_note(open_id);
    REQUIRE(mw.layer_mode() == pin_notes::core::LayerMode::Normal);
    CHECK(mw.handle_shortcut('L', true, true));
    REQUIRE(mw.layer_mode() == pin_notes::core::LayerMode::AlwaysOnTop);

    pin_notes::ui::PopOutWindow* pop = coord.open_or_focus_popout(open_id, nullptr, false);
    REQUIRE(pop != nullptr);
    REQUIRE(pop->hwnd() != nullptr);
    REQUIRE(pop->layer_mode() == pin_notes::core::LayerMode::Normal);

    mw.note_pane().set_edit_mode(coord.store(), true);
    pop->note_pane().set_edit_mode(coord.store(), true);
    REQUIRE(mw.note_pane().is_edit_mode());
    REQUIRE(pop->note_pane().is_edit_mode());

    // Phase A: 200 alternating user ping-pong edits mixing UTF-8 accents, CRLF, and printf tokens.
    std::mt19937 rng(2026u);
    constexpr std::array<const wchar_t*, 4> kSnippets = {
        L"caf\u00E9 r\u00E9sum\u00E9 na\u00EFve",
        L"%s %n 100%",
        L"alpha\u00E9 %s 100%\r\nbeta %n",
        L"na\u00EFve %s %n 100% line",
    };

    for (int i = 0; i < 200; ++i) {
        const pin_notes::core::NoteRecord* before = coord.store().find(open_id);
        REQUIRE(before != nullptr);
        const std::uint64_t prev_rev = before->content_revision;

        std::wstring payload;
        if (i == 199) {
            payload = L"# H\r\ncaf\u00E9 %s %n 100% final=199\r\n- [ ] Item\r\n";
        } else {
            const std::size_t idx = static_cast<std::size_t>(rng() % kSnippets.size());
            payload = L"# H\r\n";
            payload += kSnippets[idx];
            payload += L" step=";
            payload += std::to_wstring(i);
            payload += L"\r\n- [ ] Item\r\n";
        }

        HWND src_hwnd = (i % 2 == 0) ? mw.note_pane().editor_host().hwnd()
                                     : pop->note_pane().editor_host().hwnd();
        REQUIRE(src_hwnd != nullptr);
        pin_notes::test_platform::simulate_user_replace(src_hwnd, 0, -1, payload.c_str());

        const pin_notes::core::NoteRecord* after = coord.store().find(open_id);
        REQUIRE(after != nullptr);
        CHECK_EQ(after->content_revision, prev_rev + 1u);
        CHECK_EQ(mw.note_pane().editor_host().loaded_revision(), after->content_revision);
        CHECK_EQ(pop->note_pane().editor_host().loaded_revision(), after->content_revision);
        CHECK_EQ(mw.note_pane().editor_host().read_cr_text_utf8(),
                 pop->note_pane().editor_host().read_cr_text_utf8());
    }
    CHECK_EQ(wide_to_utf8_or_empty(read_window_text_wide(pop->hwnd())),
             std::string("sync.md *"));

    // Phase B: 90 independent LayerMode cycles (30 full periods).
    for (int i = 0; i < 90; ++i) {
        CHECK(pop->handle_shortcut('L', true, true));
    }
    CHECK_EQ(pop->layer_mode(), pin_notes::core::LayerMode::Normal);
    CHECK_EQ(mw.layer_mode(), pin_notes::core::LayerMode::AlwaysOnTop);
    const LONG_PTR exstyle = ::GetWindowLongPtrW(pop->hwnd(), GWL_EXSTYLE);
    CHECK_EQ(exstyle & (WS_EX_TOOLWINDOW | WS_EX_ACCEPTFILES), LONG_PTR{0});
    CHECK_EQ(::GetWindowLongPtrW(pop->hwnd(), GWLP_HWNDPARENT), LONG_PTR{0});

    // Phase C: 120 Chapters toggles + 120 dirty checkbox toggles in memory + 1 final Save.
    for (int i = 0; i < 120; ++i) {
        CHECK(pop->handle_shortcut(VK_OEM_5, true, false));
    }
    mw.note_pane().set_edit_mode(coord.store(), false);
    pop->note_pane().set_edit_mode(coord.store(), false);

    ScopedCallerDib dib(520, 480);
    REQUIRE(dib.valid());
    dib.clear();
    pop->paint_to_dc(dib.dc());

    const auto& checkbox_targets = pop->note_pane().view_layout().checkbox_targets;
    REQUIRE(checkbox_targets.size() == 1u);
    const std::size_t mark_offset = checkbox_targets[0].mark_offset;

    const pin_notes::core::NoteRecord* pre_cb = coord.store().find(open_id);
    REQUIRE(pre_cb != nullptr);
    const std::uint64_t rev_before_cb = pre_cb->content_revision;

    std::uint64_t rev = rev_before_cb;
    for (int i = 0; i < 120; ++i) {
        const auto toggle_res = coord.toggle_checkbox(open_id, rev, mark_offset);
        REQUIRE(toggle_res.patched);
        CHECK_EQ(toggle_res.action, pin_notes::core::CheckboxWriteAction::None);
        ++rev;
    }

    CHECK_EQ(pop->note_pane().chapters_collapsed(), false);
    const pin_notes::core::NoteRecord* post_cb = coord.store().find(open_id);
    REQUIRE(post_cb != nullptr);
    CHECK_EQ(post_cb->content_revision, rev_before_cb + 120u);
    CHECK(post_cb->body.ends_with("- [ ] Item\r\n"));

    const pin_notes::ui::SaveNoteOutcome save_res = coord.save_note(open_id);
    CHECK_EQ(save_res.status, pin_notes::ui::SaveNoteStatus::Saved);
    CHECK_EQ(wide_to_utf8_or_empty(read_window_text_wide(pop->hwnd())),
             std::string("sync.md"));

    coord.close_all_popouts();
    mw.destroy();
}

TEST(Slice35_Scale, AppCoordinator_MultiCyclePopOutSessionRestore_IsBitDeterministicWithZeroBoundsDrift) {
    // Arrange: 6 real files (3 .md, 3 .txt) + 4 Temp Notes (10 notes total).
    pin_notes::test_platform::ScopedTempDir temp_root(L"S35_Restore");
    REQUIRE(temp_root.valid());

    std::array<std::string, 6> file_u8{};
    for (int i = 0; i < 6; ++i) {
        const std::wstring ext = (i < 3) ? L".md" : L".txt";
        const std::wstring path = temp_root.path() + L"\\doc_" + std::to_wstring(i) + ext;
        const std::string body =
            "# Doc " + std::to_string(i) + "\r\nRestore test line " + std::to_string(i) + ".\r\n";
        REQUIRE(pin_notes::test_platform::write_file_bytes(path, body));
        const auto conv = pin_notes::platform::wide_to_utf8(path);
        REQUIRE(conv.has_value());
        file_u8[static_cast<std::size_t>(i)] = *conv;
    }

    pin_notes::core::SessionSnapshot seed_snap{};
    seed_snap.format_version = 1u;
    seed_snap.next_note_id = 500u;
    seed_snap.active_note_id = 1u;
    seed_snap.main_window = pin_notes::core::MainWindowState{
        true,
        pin_notes::core::LayerMode::Normal,
        pin_notes::core::WindowBounds{100, 100, 960, 640},
        false,
    };

    for (int i = 1; i <= 4; ++i) {
        pin_notes::core::NoteRecord rec{};
        rec.id = static_cast<pin_notes::core::NoteId>(i);
        rec.kind = pin_notes::core::NoteKind::Temporary;
        rec.title = "Temp_" + std::to_string(i) + ".md";
        rec.body = "# Temp " + std::to_string(i) + "\r\nBody.\r\n";
        rec.has_utf8_bom = false;
        rec.line_ending = pin_notes::core::LineEnding::Crlf;
        seed_snap.temp_notes.push_back(std::move(rec));
    }
    for (int i = 0; i < 6; ++i) {
        seed_snap.opened_notes.push_back(pin_notes::core::OpenedNoteEntry{
            static_cast<pin_notes::core::NoteId>(101 + i),
            file_u8[static_cast<std::size_t>(i)],
        });
    }

    std::vector<pin_notes::core::NoteId> valid_ids = {1u, 2u, 3u, 4u, 101u, 102u, 103u, 104u};
    std::mt19937 rng(4242u);
    std::shuffle(valid_ids.begin(), valid_ids.end(), rng);

    constexpr std::array<pin_notes::core::LayerMode, 3> kLayers = {
        pin_notes::core::LayerMode::Normal,
        pin_notes::core::LayerMode::AlwaysOnTop,
        pin_notes::core::LayerMode::DesktopPinned,
    };

    std::vector<pin_notes::core::PopOutWindowState> expected_first_seen;
    expected_first_seen.reserve(8u);
    for (std::size_t i = 0; i < valid_ids.size(); ++i) {
        pin_notes::core::PopOutWindowState st{};
        st.note_id = valid_ids[i];
        if (i == 0u) {
            st.layer = pin_notes::core::LayerMode::Normal;
            st.bounds = pin_notes::core::WindowBounds{0, 0, 200, 150};  // Sub-minimum clamp check.
            st.chapters_collapsed = false;
        } else if (i == 1u) {
            st.layer = pin_notes::core::LayerMode::AlwaysOnTop;
            st.bounds = pin_notes::core::WindowBounds{140, 160, 560, 420};  // Standard entry.
            st.chapters_collapsed = true;
        } else {
            st.layer = kLayers[i % kLayers.size()];
            st.bounds = pin_notes::core::WindowBounds{
                120 + static_cast<int>(i) * 20,
                100 + static_cast<int>(i) * 16,
                480 + static_cast<int>(i) * 12,
                360 + static_cast<int>(i) * 10,
            };
            st.chapters_collapsed = (i % 2u) != 0u;
        }
        expected_first_seen.push_back(st);
        seed_snap.popouts.push_back(st);
    }

    // Append 2 duplicates with conflicting layers/bounds (first-seen must win).
    seed_snap.popouts.push_back(pin_notes::core::PopOutWindowState{
        valid_ids[0],
        pin_notes::core::LayerMode::DesktopPinned,
        pin_notes::core::WindowBounds{300, 300, 700, 500},
        true,
    });
    seed_snap.popouts.push_back(pin_notes::core::PopOutWindowState{
        valid_ids[1],
        pin_notes::core::LayerMode::Normal,
        pin_notes::core::WindowBounds{250, 250, 620, 460},
        false,
    });

    // Append 4 orphaned note IDs (901..904) that must be deterministically pruned.
    for (pin_notes::core::NoteId orphan_id = 901u; orphan_id <= 904u; ++orphan_id) {
        seed_snap.popouts.push_back(pin_notes::core::PopOutWindowState{
            orphan_id,
            kLayers[static_cast<std::size_t>(orphan_id) % kLayers.size()],
            pin_notes::core::WindowBounds{180, 180, 520, 400},
            false,
        });
    }

    InMemorySessionStore store_a;
    InMemorySessionStore store_b;
    REQUIRE(pin_notes::core::save_session(store_a.make_io(), seed_snap).ok);
    REQUIRE(pin_notes::core::save_session(store_b.make_io(), seed_snap).ok);

    auto run_chain = [&](InMemorySessionStore& store,
                         std::array<std::string, 3>& manifests_out,
                         std::array<std::vector<pin_notes::core::PopOutWindowState>, 3>& popouts_out) {
        const pin_notes::core::NoteId first_id = expected_first_seen[0].note_id;
        for (std::size_t g = 0; g < 3u; ++g) {
            pin_notes::ui::AppCoordinator coord(make_sandboxed_services(store));
            REQUIRE(coord.init_graphics());

            const pin_notes::core::SessionLoadResult load_res = coord.load_and_hydrate_session();
            CHECK_EQ(load_res.status, pin_notes::core::SessionLoadStatus::Ok);

            store.manifest_write_count = 0u;
            const std::size_t restored =
                coord.restore_pending_popouts(::GetModuleHandleW(nullptr), false);
            CHECK_EQ(restored, std::size_t{8});
            CHECK_EQ(store.manifest_write_count, std::size_t{0});

            pin_notes::ui::PopOutWindow* focused =
                coord.open_or_focus_popout(first_id, nullptr, false);
            CHECK(focused != nullptr);
            CHECK_EQ(store.manifest_write_count, std::size_t{0});

            popouts_out[g] = coord.build_session_snapshot().popouts;
            CHECK_EQ(popouts_out[g].size(), std::size_t{8});

            coord.prepare_for_quit();
            CHECK_EQ(store.manifest_write_count, std::size_t{0});

            const pin_notes::core::SessionSaveResult save_res = coord.save_session_manifest();
            CHECK(save_res.ok);
            CHECK_EQ(store.manifest_write_count, std::size_t{1});

            const auto manifest_it =
                store.files.find(std::string(pin_notes::core::kSessionManifestRelPath));
            REQUIRE(manifest_it != store.files.end());
            manifests_out[g] = manifest_it->second;
        }
    };

    std::array<std::string, 3> manifests_a{};
    std::array<std::string, 3> manifests_b{};
    std::array<std::vector<pin_notes::core::PopOutWindowState>, 3> popouts_a{};
    std::array<std::vector<pin_notes::core::PopOutWindowState>, 3> popouts_b{};

    run_chain(store_a, manifests_a, popouts_a);
    run_chain(store_b, manifests_b, popouts_b);

    // Assert: bit-identical manifests and states across independent chains & generations.
    for (std::size_t g = 0; g < 3u; ++g) {
        CHECK_EQ(manifests_a[g], manifests_b[g]);
        CHECK(popout_vectors_equal(popouts_a[g], popouts_b[g]));
    }

    REQUIRE(popouts_a[0].size() == 8u);
    CHECK(popout_vectors_equal(popouts_a[1], popouts_a[0]));
    CHECK(popout_vectors_equal(popouts_a[2], popouts_a[0]));

    for (std::size_t i = 0; i < 8u; ++i) {
        CHECK_EQ(popouts_a[0][i].note_id, expected_first_seen[i].note_id);
        CHECK_EQ(popouts_a[0][i].layer, expected_first_seen[i].layer);
        CHECK_EQ(popouts_a[0][i].chapters_collapsed, expected_first_seen[i].chapters_collapsed);
    }

    // Sub-minimum entry clamps once to >= 300x220; standard entry keeps exact bounds.
    CHECK(popouts_a[0][0].bounds.width >= 300);
    CHECK(popouts_a[0][0].bounds.height >= 220);
    CHECK(popouts_a[0][1].bounds == expected_first_seen[1].bounds);
}
