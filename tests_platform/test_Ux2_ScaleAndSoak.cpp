#include "TestFramework.hpp"
#include "PlatformTestHelpers.hpp"
#include "core/LayoutModel.hpp"
#include "core/NoteTypes.hpp"
#include "platform/AppPaths.hpp"
#include "platform/Win32Handles.hpp"
#include "ui/AppCoordinator.hpp"
#include "ui/ClassicInfoTip.hpp"
#include "ui/FontLoader.hpp"
#include "ui/MainWindow.hpp"
#include "ui/NotePaneView.hpp"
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
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using pin_notes::core::ChaptersVisibility;
using pin_notes::core::MainWindowLayout;
using pin_notes::core::NoteFormat;
using pin_notes::core::NoteId;
using pin_notes::core::RectDip;
using pin_notes::core::SessionIO;
using pin_notes::core::SizeDip;
using pin_notes::platform::UniqueGdiObject;
using pin_notes::platform::UniqueMemoryDc;
using pin_notes::test_platform::ScopedHiddenWindow;
using pin_notes::test_platform::ScopedTempDir;
using pin_notes::test_platform::write_file_bytes;
using pin_notes::ui::AppCoordinator;
using pin_notes::ui::ClassicIcon;
using pin_notes::ui::ClassicInfoTip;
using pin_notes::ui::CoordinatorServices;
using pin_notes::ui::FontLoader;
using pin_notes::ui::MainWindow;
using pin_notes::ui::OpenFileOutcome;
using pin_notes::ui::OpenFileStatus;
using pin_notes::ui::SearchBar;
using pin_notes::ui::compute_win98_main_layout;
using pin_notes::ui::default_win98_theme;
using pin_notes::ui::dip_to_px;
using pin_notes::ui::draw_pixel_icon;
using pin_notes::ui::next_word_end;
using pin_notes::ui::prev_word_start;
using pin_notes::ui::to_win_rect;

constexpr std::array<float, 8> kDpiScales = {
    1.0f, 1.25f, 1.5f, 1.75f, 2.0f, 2.25f, 2.5f, 3.0f,
};

constexpr std::array<ClassicIcon, 10> kAllClassicIcons = {
    ClassicIcon::LayerNormal,
    ClassicIcon::LayerTop,
    ClassicIcon::LayerDesktop,
    ClassicIcon::Search,
    ClassicIcon::EditPencil,
    ClassicIcon::ViewPage,
    ClassicIcon::LeftPanel,
    ClassicIcon::Chapters,
    ClassicIcon::LockOpen,
    ClassicIcon::LockClosed,
};

constexpr wchar_t kScaleSearchHostClass[] = L"PinNotesUx2ScaleSearchHost";

constexpr std::uint32_t colorref_to_dib_rgb(COLORREF c) noexcept {
    return (static_cast<std::uint32_t>(GetRValue(c)) << 16) |
           (static_cast<std::uint32_t>(GetGValue(c)) << 8) |
           static_cast<std::uint32_t>(GetBValue(c));
}

bool is_empty_rect(const RECT& rc) noexcept {
    return rc.right <= rc.left || rc.bottom <= rc.top;
}

bool is_non_inverted_non_empty(const RECT& rc) noexcept {
    return rc.left < rc.right && rc.top < rc.bottom;
}

bool rect_inside(const RECT& inner, const RECT& outer) noexcept {
    return inner.left >= outer.left && inner.right <= outer.right &&
           inner.top >= outer.top && inner.bottom <= outer.bottom;
}

void append_rect(std::vector<LONG>& out, const RECT& rc) {
    out.push_back(rc.left);
    out.push_back(rc.top);
    out.push_back(rc.right);
    out.push_back(rc.bottom);
}

DWORD count_gdi_objects() noexcept {
    return ::GetGuiResources(::GetCurrentProcess(), GR_GDIOBJECTS);
}

DWORD count_user_objects() noexcept {
    return ::GetGuiResources(::GetCurrentProcess(), GR_USEROBJECTS);
}

bool is_layer_icon(ClassicIcon icon) noexcept {
    return icon == ClassicIcon::LayerNormal || icon == ClassicIcon::LayerTop ||
           icon == ClassicIcon::LayerDesktop;
}

bool icon_requires_accent(ClassicIcon icon) noexcept {
    return icon == ClassicIcon::LayerDesktop || icon == ClassicIcon::LeftPanel;
}

class DibCanvas {
public:
    DibCanvas(int width, int height) noexcept : width_(width), height_(height) {
        if (width_ <= 0 || height_ <= 0) {
            return;
        }
        dc_.reset(::CreateCompatibleDC(nullptr));
        if (!dc_) {
            return;
        }
        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = width_;
        bmi.bmiHeader.biHeight = -height_;  // Top-down 32bpp BI_RGB DIB.
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;

        void* raw_bits = nullptr;
        dib_.reset(::CreateDIBSection(dc_.get(), &bmi, DIB_RGB_COLORS, &raw_bits, nullptr, 0));
        if (!dib_ || raw_bits == nullptr) {
            dib_.reset();
            dc_.reset();
            return;
        }
        HGDIOBJ prev = ::SelectObject(dc_.get(), dib_.get());
        if (prev == nullptr || prev == HGDI_ERROR) {
            dib_.reset();
            dc_.reset();
            return;
        }
        old_bmp_ = prev;
        bits_ = static_cast<std::uint32_t*>(raw_bits);
    }

    ~DibCanvas() noexcept {
        if (dc_ && old_bmp_ != nullptr) {
            ::SelectObject(dc_.get(), old_bmp_);
            old_bmp_ = nullptr;
        }
        bits_ = nullptr;
    }

    DibCanvas(const DibCanvas&) = delete;
    DibCanvas& operator=(const DibCanvas&) = delete;

    bool valid() const noexcept { return dc_ && dib_ && bits_ != nullptr; }
    HDC dc() const noexcept { return dc_.get(); }
    int width() const noexcept { return width_; }
    int height() const noexcept { return height_; }

    void clear(COLORREF color) noexcept {
        if (!valid()) {
            return;
        }
        const std::uint32_t px = colorref_to_dib_rgb(color);
        const std::size_t count =
            static_cast<std::size_t>(width_) * static_cast<std::size_t>(height_);
        std::fill_n(bits_, count, px);
    }

    std::uint32_t pixel_rgb(int x, int y) const noexcept {
        return bits_[static_cast<std::size_t>(y) * static_cast<std::size_t>(width_) +
                     static_cast<std::size_t>(x)] &
               0x00FFFFFFu;
    }

    std::vector<std::uint32_t> snapshot_rgb() const {
        const std::size_t count =
            static_cast<std::size_t>(width_) * static_cast<std::size_t>(height_);
        std::vector<std::uint32_t> out(count);
        for (std::size_t i = 0; i < count; ++i) {
            out[i] = bits_[i] & 0x00FFFFFFu;
        }
        return out;
    }

private:
    int width_ = 0;
    int height_ = 0;
    UniqueMemoryDc dc_{};
    UniqueGdiObject<HBITMAP> dib_{};
    HGDIOBJ old_bmp_ = nullptr;
    std::uint32_t* bits_ = nullptr;
};

class ScopedSearchHostWindow {
public:
    ScopedSearchHostWindow() noexcept {
        HINSTANCE hinst = ::GetModuleHandleW(nullptr);
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = &ScopedSearchHostWindow::static_wnd_proc;
        wc.hInstance = hinst;
        wc.lpszClassName = kScaleSearchHostClass;

        if (::RegisterClassExW(&wc) != 0) {
            registered_ = true;
        } else if (::GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
            return;
        }

        // Strictly hidden WS_POPUP (never passes WS_VISIBLE or calls ShowWindow).
        hwnd_ = ::CreateWindowExW(0, kScaleSearchHostClass, L"", WS_POPUP, 0, 0, 320, 120,
                                  nullptr, nullptr, hinst, this);
    }

    ~ScopedSearchHostWindow() noexcept {
        bar_ = nullptr;
        if (hwnd_ != nullptr) {
            ::DestroyWindow(hwnd_);
            hwnd_ = nullptr;
        }
        if (registered_) {
            ::UnregisterClassW(kScaleSearchHostClass, ::GetModuleHandleW(nullptr));
            registered_ = false;
        }
    }

    ScopedSearchHostWindow(const ScopedSearchHostWindow&) = delete;
    ScopedSearchHostWindow& operator=(const ScopedSearchHostWindow&) = delete;

    bool valid() const noexcept { return hwnd_ != nullptr && ::IsWindow(hwnd_) != FALSE; }
    HWND hwnd() const noexcept { return hwnd_; }
    void attach_search_bar(SearchBar* bar) noexcept { bar_ = bar; }

private:
    static LRESULT CALLBACK static_wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
        ScopedSearchHostWindow* self = nullptr;
        if (msg == WM_NCCREATE) {
            const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lparam);
            self = static_cast<ScopedSearchHostWindow*>(cs->lpCreateParams);
            ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        } else {
            self = reinterpret_cast<ScopedSearchHostWindow*>(
                ::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        }

        if (self != nullptr && msg == WM_COMMAND && self->bar_ != nullptr) {
            if (self->bar_->handle_command(wparam, lparam)) {
                return 0;
            }
        }
        return ::DefWindowProcW(hwnd, msg, wparam, lparam);
    }

    HWND hwnd_ = nullptr;
    SearchBar* bar_ = nullptr;
    bool registered_ = false;
};

struct InMemorySessionStore {
    std::vector<std::pair<std::string, std::string>> files;

    SessionIO make_io() {
        SessionIO io{};
        io.read_bytes = [this](std::string_view rel_path) -> std::optional<std::string> {
            for (const auto& entry : files) {
                if (entry.first == rel_path) {
                    return entry.second;
                }
            }
            return std::nullopt;
        };
        io.write_atomic = [this](std::string_view rel_path, std::string_view bytes) -> bool {
            for (auto& entry : files) {
                if (entry.first == rel_path) {
                    entry.second.assign(bytes);
                    return true;
                }
            }
            files.emplace_back(std::string(rel_path), std::string(bytes));
            return true;
        };
        io.remove = [this](std::string_view rel_path) -> bool {
            for (auto it = files.begin(); it != files.end(); ++it) {
                if (it->first == rel_path) {
                    files.erase(it);
                    return true;
                }
            }
            return false;
        };
        return io;
    }
};

// Keeps MainWindow tests sandboxed and well within the < 200ms budget by replacing
// repeated temp-note FlushFileBuffers calls with an in-memory SessionIO while still
// reading real opened .md/.txt files from disk.
CoordinatorServices make_headless_services(const std::wstring& appdata_dir,
                                           InMemorySessionStore& session_store) {
    (void)appdata_dir;
    CoordinatorServices services{};
    services.session_io = session_store.make_io();
    services.is_startup_enabled = []() { return false; };
    services.set_startup_enabled = [](bool, std::wstring_view) { return true; };
    services.get_exe_path = []() { return std::wstring(L"C:\\PinNotesTest\\PinNotes.exe"); };
    services.show_message_box = [](HWND, std::wstring_view, std::wstring_view, UINT) {};
    services.open_hyperlink = [](std::string_view) { return true; };
    services.now_ms = []() -> std::uint64_t { return 1000u; };
    services.enable_tray = false;
    services.enable_file_watcher = false;
    return services;
}

struct LayoutCase {
    float width = 0.0f;
    float height = 0.0f;
    bool integer_width = false;
};

struct ClampProbe {
    std::size_t work_idx = 0;
    RECT anchor{};
    int tip_w = 0;
    int tip_h = 0;
    int gap = 0;
};

std::vector<RECT> collect_non_empty_panel_rects(const MainWindowLayout& layout, float dpi_scale) {
    const std::array<const RectDip*, 5> ordered = {
        &layout.left_panel,
        &layout.left_splitter,
        &layout.middle_panel,
        &layout.chapters_splitter,
        &layout.chapters_panel,
    };
    std::vector<RECT> rects;
    rects.reserve(ordered.size());
    for (const RectDip* r : ordered) {
        if (!r->empty()) {
            const RECT px = to_win_rect(*r, dpi_scale);
            if (!is_empty_rect(px)) {
                rects.push_back(px);
            }
        }
    }
    return rects;
}

void record_main_layout_rects(std::vector<LONG>& out,
                              const MainWindowLayout& layout,
                              float dpi_scale) {
    append_rect(out, to_win_rect(layout.title_bar, dpi_scale));
    append_rect(out, to_win_rect(layout.left_panel, dpi_scale));
    append_rect(out, to_win_rect(layout.left_splitter, dpi_scale));
    append_rect(out, to_win_rect(layout.middle_panel, dpi_scale));
    append_rect(out, to_win_rect(layout.chapters_splitter, dpi_scale));
    append_rect(out, to_win_rect(layout.chapters_panel, dpi_scale));
}

RECT make_icon_inner_rect(ClassicIcon icon, float dpi_scale, int origin_x, int origin_y) noexcept {
    const float btn_w_dip = is_layer_icon(icon) ? 16.0f : 20.0f;
    const float btn_h_dip = is_layer_icon(icon) ? 14.0f : 18.0f;
    const int btn_w_px = dip_to_px(btn_w_dip, dpi_scale);
    const int btn_h_px = dip_to_px(btn_h_dip, dpi_scale);
    return RECT{
        origin_x,
        origin_y,
        origin_x + std::max(1, btn_w_px - 4),
        origin_y + std::max(1, btn_h_px - 4),
    };
}

}  // namespace

TEST(SliceUx2_ScaleAndSoak,
     CollapsedMainLayoutAndPixelIcons_MultiDpiSeededSweep_DeterministicAndZeroLeak) {
    // Part A: 1,024 seeded layout cases (128 sizes x 8 DPI scales), two passes for determinism.
    std::mt19937 rng{0x02C011A9u};
    std::uniform_int_distribution<int> int_w_dist(200, 3840);
    std::uniform_int_distribution<int> int_h_dist(240, 1440);
    std::uniform_int_distribution<int> frac_w_base_dist(200, 3839);
    std::uniform_int_distribution<int> frac_h_base_dist(240, 1439);
    std::uniform_real_distribution<float> frac_dist(0.05f, 0.95f);

    std::vector<LayoutCase> cases;
    cases.reserve(128);
    for (int i = 0; i < 64; ++i) {
        cases.push_back(LayoutCase{
            static_cast<float>(int_w_dist(rng)),
            static_cast<float>(int_h_dist(rng)),
            true,
        });
    }
    for (int i = 0; i < 64; ++i) {
        cases.push_back(LayoutCase{
            static_cast<float>(frac_w_base_dist(rng)) + frac_dist(rng),
            static_cast<float>(frac_h_base_dist(rng)) + frac_dist(rng),
            false,
        });
    }

    auto verify_layout_panels = [&](const MainWindowLayout& layout, float scale, bool int_width) {
        const std::vector<RECT> panels = collect_non_empty_panel_rects(layout, scale);
        for (const RECT& rc : panels) {
            CHECK(is_non_inverted_non_empty(rc));
        }
        for (std::size_t i = 1; i < panels.size(); ++i) {
            const RECT& prev = panels[i - 1];
            const RECT& curr = panels[i];
            CHECK(prev.right <= curr.left);
            const int seam_err = std::abs(static_cast<int>(curr.left - prev.right));
            if (int_width) {
                CHECK_EQ(seam_err, 0);
            } else {
                CHECK(seam_err <= 1);
            }
        }
    };

    std::array<std::vector<LONG>, 2> layout_passes;
    for (std::size_t pass = 0; pass < 2; ++pass) {
        layout_passes[pass].reserve(cases.size() * kDpiScales.size() * 48u);
        for (float scale : kDpiScales) {
            for (const LayoutCase& c : cases) {
                const SizeDip size{c.width, c.height};
                const MainWindowLayout exp = compute_win98_main_layout(
                    size, NoteFormat::Markdown, ChaptersVisibility::Expanded, false, false);
                const MainWindowLayout col = compute_win98_main_layout(
                    size, NoteFormat::Markdown, ChaptersVisibility::Expanded, false, true);

                if (pass == 0) {
                    if (col.show_chapters_panel == exp.show_chapters_panel) {
                        CHECK(col.middle_panel.width + 0.001f >= exp.middle_panel.width);
                    } else {
                        // In narrow [511, 531) DIP widths, collapsing Left Panel unlocks Chapters.
                        CHECK(col.show_chapters_panel && !exp.show_chapters_panel);
                        const float col_right_span = col.middle_panel.width +
                                                     col.chapters_splitter.width +
                                                     col.chapters_panel.width;
                        CHECK(col_right_span + 0.001f >= exp.middle_panel.width);
                    }
                    verify_layout_panels(exp, scale, c.integer_width);
                    verify_layout_panels(col, scale, c.integer_width);
                }

                record_main_layout_rects(layout_passes[pass], exp, scale);
                record_main_layout_rects(layout_passes[pass], col, scale);
            }
        }
    }
    CHECK_EQ(layout_passes[0].size(), layout_passes[1].size());
    CHECK(layout_passes[0] == layout_passes[1]);

    // Part B: 10 icons x 8 DPIs live-button DIB soak + 1,000 cycled draws, zero GDI leak.
    constexpr COLORREF kBgColor = RGB(255, 0, 255);
    constexpr COLORREF kPrimaryInk = RGB(0, 0, 0);
    constexpr COLORREF kAccentColor = RGB(10, 36, 106);
    constexpr COLORREF kSentinel = RGB(123, 45, 201);
    constexpr std::uint32_t kBgRgb = colorref_to_dib_rgb(kBgColor);
    constexpr std::uint32_t kPrimaryRgb = colorref_to_dib_rgb(kPrimaryInk);
    constexpr std::uint32_t kAccentRgb = colorref_to_dib_rgb(kAccentColor);

    DibCanvas canvas(96, 96);
    REQUIRE(canvas.valid());

    // Two warmup draws before snapshotting GDI handle baseline.
    for (std::size_t w = 0; w < 2u; ++w) {
        const RECT warm_rc = make_icon_inner_rect(kAllClassicIcons[w], kDpiScales[w], 12, 12);
        canvas.clear(kBgColor);
        ::SetDCBrushColor(canvas.dc(), kSentinel);
        draw_pixel_icon(canvas.dc(), warm_rc, kAllClassicIcons[w], kPrimaryInk, kDpiScales[w],
                        kAccentColor);
    }
    const DWORD gdi_warmup = count_gdi_objects();

    for (ClassicIcon icon : kAllClassicIcons) {
        for (float scale : kDpiScales) {
            const RECT inner_rc = make_icon_inner_rect(icon, scale, 12, 12);
            REQUIRE(inner_rc.left >= 4 && inner_rc.top >= 4 &&
                    inner_rc.right <= canvas.width() - 4 &&
                    inner_rc.bottom <= canvas.height() - 4);

            canvas.clear(kBgColor);
            ::SetDCBrushColor(canvas.dc(), kSentinel);
            draw_pixel_icon(canvas.dc(), inner_rc, icon, kPrimaryInk, scale, kAccentColor);
            CHECK_EQ(::GetDCBrushColor(canvas.dc()), kSentinel);
            const std::vector<std::uint32_t> pass1_px = canvas.snapshot_rgb();

            std::size_t outside_bleed = 0;
            std::size_t primary_inside = 0;
            std::size_t accent_inside = 0;
            for (int y = 0; y < canvas.height(); ++y) {
                for (int x = 0; x < canvas.width(); ++x) {
                    const std::uint32_t px = canvas.pixel_rgb(x, y);
                    const bool inside = (x >= inner_rc.left && x < inner_rc.right &&
                                         y >= inner_rc.top && y < inner_rc.bottom);
                    if (!inside) {
                        if (px != kBgRgb) {
                            ++outside_bleed;
                        }
                    } else if (px == kPrimaryRgb) {
                        ++primary_inside;
                    } else if (px == kAccentRgb) {
                        ++accent_inside;
                    }
                }
            }
            CHECK_EQ(outside_bleed, std::size_t{0});
            CHECK(primary_inside >= std::size_t{12});
            if (icon_requires_accent(icon)) {
                CHECK(accent_inside >= std::size_t{8});
            }

            canvas.clear(kBgColor);
            ::SetDCBrushColor(canvas.dc(), kSentinel);
            draw_pixel_icon(canvas.dc(), inner_rc, icon, kPrimaryInk, scale, kAccentColor);
            CHECK_EQ(::GetDCBrushColor(canvas.dc()), kSentinel);
            const std::vector<std::uint32_t> pass2_px = canvas.snapshot_rgb();
            CHECK(pass1_px == pass2_px);
        }
    }

    for (std::size_t i = 0; i < 1000u; ++i) {
        const ClassicIcon icon = kAllClassicIcons[i % kAllClassicIcons.size()];
        const float scale = kDpiScales[(i / kAllClassicIcons.size()) % kDpiScales.size()];
        const RECT inner_rc = make_icon_inner_rect(icon, scale, 12, 12);
        canvas.clear(kBgColor);
        ::SetDCBrushColor(canvas.dc(), kSentinel);
        draw_pixel_icon(canvas.dc(), inner_rc, icon, kPrimaryInk, scale, kAccentColor);
    }
    const DWORD gdi_after = count_gdi_objects();
    CHECK(gdi_after <= gdi_warmup);
}

TEST(SliceUx2_ScaleAndSoak,
     ClassicInfoTip_BoundedMultiMonitorClampingAnd500CycleDpiSoak_ZeroLeak) {
    // Part A: 1,000 bounded multi-monitor clamping probes + exact flip-edge cases.
    constexpr std::array<RECT, 3> kWorkAreas = {
        RECT{-1920, -1080, 0, 0},
        RECT{0, 0, 1920, 1080},
        RECT{1920, 0, 4480, 1440},
    };

    std::mt19937 rng{0xC1A551C2u};
    std::uniform_int_distribution<std::size_t> work_dist(0, kWorkAreas.size() - 1u);
    std::uniform_int_distribution<int> anchor_w_dist(1, 160);
    std::uniform_int_distribution<int> anchor_h_dist(1, 80);
    std::uniform_int_distribution<int> tip_w_dist(24, 420);
    std::uniform_int_distribution<int> tip_h_dist(14, 64);
    std::uniform_int_distribution<int> gap_dist(0, 12);

    std::vector<ClampProbe> probes;
    probes.reserve(1000);
    for (int i = 0; i < 1000; ++i) {
        const std::size_t wi = work_dist(rng);
        const RECT& work = kWorkAreas[wi];
        std::uniform_int_distribution<int> ax_dist(work.left - 80, work.right + 80);
        std::uniform_int_distribution<int> ay_dist(work.top - 80, work.bottom + 80);
        const int ax = ax_dist(rng);
        const int ay = ay_dist(rng);
        const int aw = anchor_w_dist(rng);
        const int ah = anchor_h_dist(rng);
        probes.push_back(ClampProbe{
            wi,
            RECT{ax, ay, ax + aw, ay + ah},
            tip_w_dist(rng),
            tip_h_dist(rng),
            gap_dist(rng),
        });
    }

    constexpr RECT kFlipWork{0, 0, 800, 600};
    constexpr RECT kAnchorStay{100, 550, 140, 574};
    constexpr RECT kAnchorFlip{100, 551, 140, 575};
    constexpr int kFlipTipW = 120;
    constexpr int kFlipTipH = 22;
    constexpr int kFlipGap = 4;

    std::array<std::vector<LONG>, 2> clamp_passes;
    for (std::size_t pass = 0; pass < 2; ++pass) {
        clamp_passes[pass].reserve((probes.size() + 2u) * 4u);
        for (const ClampProbe& p : probes) {
            const RECT& work = kWorkAreas[p.work_idx];
            const RECT r = ClassicInfoTip::compute_popup_rect(p.anchor, p.tip_w, p.tip_h, work,
                                                              p.gap);
            if (pass == 0) {
                CHECK(r.left >= work.left);
                CHECK(r.right <= work.right);
                CHECK(r.top >= work.top);
                CHECK(r.bottom <= work.bottom);
                CHECK_EQ(r.right - r.left, static_cast<LONG>(p.tip_w));
                CHECK_EQ(r.bottom - r.top, static_cast<LONG>(p.tip_h));
            }
            append_rect(clamp_passes[pass], r);
        }

        const RECT r_stay = ClassicInfoTip::compute_popup_rect(kAnchorStay, kFlipTipW, kFlipTipH,
                                                               kFlipWork, kFlipGap);
        const RECT r_flip = ClassicInfoTip::compute_popup_rect(kAnchorFlip, kFlipTipW, kFlipTipH,
                                                               kFlipWork, kFlipGap);
        if (pass == 0) {
            // 574 + 4 + 22 == 600 == work.bottom -> stays below.
            CHECK_EQ(r_stay.top, 578L);
            CHECK_EQ(r_stay.bottom, 600L);
            // 575 + 4 + 22 == 601 > work.bottom -> flips above.
            CHECK_EQ(r_flip.bottom, 547L);
            CHECK_EQ(r_flip.top, 525L);
        }
        append_rect(clamp_passes[pass], r_stay);
        append_rect(clamp_passes[pass], r_flip);
    }
    CHECK(clamp_passes[0] == clamp_passes[1]);

    // Part B: 500-cycle DPI resource rebuild soak, zero GDI/USER leak.
    FontLoader fonts;
    (void)fonts.load_default(nullptr);
    ScopedHiddenWindow owner(L"Ux2InfoTipSoak");
    REQUIRE(owner.valid());

    ClassicInfoTip tip;
    REQUIRE(tip.create(::GetModuleHandleW(nullptr), &fonts, &default_win98_theme()));
    const HWND fg_before = ::GetForegroundWindow();
    const RECT anchor{10, 10, 30, 28};

    // Two warmup cycles before snapshotting GDI/USER baselines.
    for (int w = 0; w < 2; ++w) {
        const float dpi = kDpiScales[static_cast<std::size_t>(w)];
        const std::wstring text(16u, static_cast<wchar_t>(L'W' + w));
        tip.update_hover(owner.hwnd(), w + 1, anchor, text, dpi);
        tip.show_now(owner.hwnd(), w + 1, anchor, text, dpi);
        tip.hide();
    }
    const DWORD gdi_warmup = count_gdi_objects();
    const DWORD user_warmup = count_user_objects();

    for (int i = 0; i < 500; ++i) {
        const float dpi = kDpiScales[static_cast<std::size_t>(i) % kDpiScales.size()];
        const std::size_t text_len = 1u + (static_cast<std::size_t>(i) % 256u);
        const std::wstring text(text_len, static_cast<wchar_t>(L'A' + (i % 26)));
        const int zone_id = i + 10;

        tip.update_hover(owner.hwnd(), zone_id, anchor, text, dpi);
        tip.show_now(owner.hwnd(), zone_id, anchor, text, dpi);
        tip.hide();
    }

    tip.destroy();
    CHECK(!tip.is_shown());
    CHECK(!tip.is_timer_armed());
    CHECK_EQ(tip.active_zone_id(), -1);
    CHECK(tip.hwnd() == nullptr);
    CHECK_EQ(::IsWindowVisible(owner.hwnd()), FALSE);
    CHECK_EQ(::GetForegroundWindow(), fg_before);

    const DWORD gdi_after = count_gdi_objects();
    const DWORD user_after = count_user_objects();
    CHECK(gdi_after <= gdi_warmup);
    CHECK(user_after <= user_warmup);
}

TEST(SliceUx2_ScaleAndSoak,
     SearchBar_UnicodeWordBoundaryMonotonicityAnd200CycleLayoutSoak_ZeroLeak) {
    // Part A: 500 seeded BMP Unicode/ASCII/punctuation word-boundary property soak.
    constexpr std::array<wchar_t, 20> kAlphabet = {
        L'a',
        L'z',
        L'A',
        L'Z',
        L'0',
        L'9',
        L'_',
        L' ',
        L'\t',
        static_cast<wchar_t>(0x00A0),
        static_cast<wchar_t>(0x3000),
        L'-',
        L'.',
        static_cast<wchar_t>(0x2014),
        static_cast<wchar_t>(0x3001),
        static_cast<wchar_t>(0xFF01),
        static_cast<wchar_t>(0x00E9),
        static_cast<wchar_t>(0x00FC),
        static_cast<wchar_t>(0x65E5),
        static_cast<wchar_t>(0x672C),
    };

    std::mt19937 rng{0x5EAC4B42u};
    std::uniform_int_distribution<std::size_t> len_dist(0, 64);
    std::uniform_int_distribution<std::size_t> char_dist(0, kAlphabet.size() - 1u);

    for (int i = 0; i < 500; ++i) {
        const std::size_t len = (i == 0) ? 0u : len_dist(rng);
        std::wstring s;
        s.reserve(len);
        for (std::size_t j = 0; j < len; ++j) {
            s.push_back(kAlphabet[char_dist(rng)]);
        }

        // Forward walk from 0 must strictly advance and converge to s.size() in <= s.size() steps.
        std::size_t fwd_pos = 0;
        std::size_t fwd_steps = 0;
        while (fwd_pos < s.size()) {
            const std::size_t next = next_word_end(s, fwd_pos);
            CHECK(next > fwd_pos);
            CHECK(next <= s.size());
            fwd_pos = next;
            ++fwd_steps;
            if (fwd_steps > s.size()) {
                break;
            }
        }
        CHECK_EQ(fwd_pos, s.size());
        CHECK(fwd_steps <= s.size());
        CHECK_EQ(next_word_end(s, s.size()), s.size());

        // Backward walk from s.size() must strictly decrease and converge to 0 in <= s.size() steps.
        std::size_t bwd_pos = s.size();
        std::size_t bwd_steps = 0;
        while (bwd_pos > 0) {
            const std::size_t prev = prev_word_start(s, bwd_pos);
            CHECK(prev < bwd_pos);
            bwd_pos = prev;
            ++bwd_steps;
            if (bwd_steps > s.size()) {
                break;
            }
        }
        CHECK_EQ(bwd_pos, std::size_t{0});
        CHECK(bwd_steps <= s.size());
        CHECK_EQ(prev_word_start(s, 0), std::size_t{0});
    }

    // Part B: 200-cycle live hidden SearchBar resize/DPI/visibility soak.
    ScopedSearchHostWindow host;
    REQUIRE(host.valid());

    SearchBar bar;
    REQUIRE(bar.create(host.hwnd(), ::GetModuleHandleW(nullptr), &default_win98_theme(), 1.0f,
                       1002));
    host.attach_search_bar(&bar);
    CHECK_EQ(::IsWindowVisible(host.hwnd()), FALSE);

    constexpr std::array<int, 5> kWidths = {16, 24, 32, 48, 220};
    constexpr std::array<float, 7> kLayoutDpis = {1.0f, 1.25f, 1.5f, 1.75f, 2.0f, 2.5f, 3.0f};
    const std::array<std::wstring, 3> kQueries = {
        L"",
        L"alpha beta",
        std::wstring(1024, L'q'),
    };

    // Two warmup cycles before snapshotting GDI/USER baselines.
    for (int w = 0; w < 2; ++w) {
        const float dpi = kLayoutDpis[static_cast<std::size_t>(w)];
        const RECT well{8, 8, 8 + kWidths[static_cast<std::size_t>(w) + 3u],
                        8 + dip_to_px(26.0f, dpi)};
        ::SetWindowTextW(bar.edit_hwnd(), kQueries[static_cast<std::size_t>(w)].c_str());
        (void)bar.update_layout(well, (w == 0), dpi, nullptr);
    }
    const DWORD gdi_warmup = count_gdi_objects();
    const DWORD user_warmup = count_user_objects();

    std::array<std::vector<LONG>, 2> layout_passes;
    for (std::size_t pass = 0; pass < 2; ++pass) {
        layout_passes[pass].reserve(200u * 12u);
        for (std::size_t cycle = 0; cycle < 200u; ++cycle) {
            const int width = kWidths[cycle % kWidths.size()];
            const float dpi = kLayoutDpis[cycle % kLayoutDpis.size()];
            const std::wstring& query = kQueries[cycle % kQueries.size()];
            const bool visible = (cycle % 4u != 0u);
            const int well_h = dip_to_px(26.0f, dpi);
            const RECT well{8, 8, 8 + width, 8 + well_h};

            ::SetWindowTextW(bar.edit_hwnd(), query.c_str());
            (void)bar.update_layout(well, visible, dpi, nullptr);

            const RECT icon = bar.icon_rect_px();
            const RECT edit = bar.edit_rect_px();
            const RECT clr = bar.clear_button_rect_px();
            append_rect(layout_passes[pass], icon);
            append_rect(layout_passes[pass], edit);
            append_rect(layout_passes[pass], clr);

            if (pass == 0) {
                CHECK_EQ(bar.has_query(), !query.empty());
                if (!visible) {
                    CHECK(is_empty_rect(icon));
                    CHECK(is_empty_rect(edit));
                    CHECK(is_empty_rect(clr));
                    CHECK(!bar.hit_clear_button(well.left + 1, well.top + 1));
                    CHECK(!bar.hit_clear_button(well.right - 2, well.top + well_h / 2));
                    CHECK(!bar.hit_clear_button(0, 0));
                } else {
                    const bool has_icon = !is_empty_rect(icon);
                    const bool has_edit = !is_empty_rect(edit);
                    const bool has_clr = !is_empty_rect(clr);
                    if (has_icon) {
                        CHECK(is_non_inverted_non_empty(icon));
                        CHECK(rect_inside(icon, well));
                    }
                    if (has_edit) {
                        CHECK(is_non_inverted_non_empty(edit));
                        CHECK(rect_inside(edit, well));
                    }
                    if (has_clr) {
                        CHECK(is_non_inverted_non_empty(clr));
                        CHECK(rect_inside(clr, well));
                    }
                    if (has_icon && has_edit) {
                        CHECK(icon.right <= edit.left);
                    }
                    if (has_edit && has_clr) {
                        CHECK(edit.right <= clr.left);
                    }
                    if (has_icon && has_clr) {
                        CHECK(icon.right <= clr.left);
                    }
                }
            }
        }
    }
    CHECK(layout_passes[0] == layout_passes[1]);
    CHECK_EQ(::IsWindowVisible(host.hwnd()), FALSE);

    bar.destroy();
    CHECK(bar.edit_hwnd() == nullptr);
    const DWORD gdi_after = count_gdi_objects();
    const DWORD user_after = count_user_objects();
    CHECK(gdi_after <= gdi_warmup);
    CHECK(user_after <= user_warmup);
}

TEST(SliceUx2_ScaleAndSoak,
     MainWindow_CtrlBToggleChurnAcross64Notes_ZeroDriftNoStuckTipAndZeroLeak) {
    ScopedTempDir tmp(L"Ux2_Churn64");
    REQUIRE(tmp.valid());
    const std::wstring appdata = tmp.create_subdir(L"appdata");
    const std::wstring notes = tmp.create_subdir(L"notes");
    REQUIRE(!appdata.empty());
    REQUIRE(!notes.empty());

    InMemorySessionStore mem_session;
    AppCoordinator coord{make_headless_services(appdata, mem_session)};
    REQUIRE(coord.init_graphics());

    enum class SeedKind {
        Temp,
        OpenedMd,
        OpenedTxt,
    };
    struct SeedSpec {
        SeedKind kind = SeedKind::Temp;
        int index = 0;
    };

    std::vector<SeedSpec> specs;
    specs.reserve(64);
    for (int i = 0; i < 32; ++i) {
        specs.push_back(SeedSpec{SeedKind::Temp, i});
    }
    for (int i = 0; i < 16; ++i) {
        specs.push_back(SeedSpec{SeedKind::OpenedMd, i});
        specs.push_back(SeedSpec{SeedKind::OpenedTxt, i});
    }

    std::mt19937 rng{0x02B64064u};
    std::shuffle(specs.begin(), specs.end(), rng);

    std::vector<NoteId> temp_ids;
    std::vector<NoteId> md_ids;
    std::vector<NoteId> txt_ids;
    temp_ids.reserve(32);
    md_ids.reserve(16);
    txt_ids.reserve(16);

    for (const SeedSpec& spec : specs) {
        if (spec.kind == SeedKind::Temp) {
            const NoteId id = coord.create_temporary_note();
            REQUIRE(id != pin_notes::core::kInvalidNoteId);
            const std::string title = "Temp note " + std::to_string(spec.index + 1);
            REQUIRE(coord.rename_temporary_note(id, title));
            temp_ids.push_back(id);
        } else if (spec.kind == SeedKind::OpenedMd) {
            const std::wstring path =
                notes + L"\\md_note_" + std::to_wstring(spec.index + 1) + L".md";
            REQUIRE(write_file_bytes(path, "# Heading\r\ncontent\r\n"));
            const OpenFileOutcome opened = coord.open_file_from_wide_path(path);
            REQUIRE(opened.status == OpenFileStatus::Ok);
            md_ids.push_back(opened.note_id);
        } else {
            const std::wstring path =
                notes + L"\\txt_note_" + std::to_wstring(spec.index + 1) + L".txt";
            REQUIRE(write_file_bytes(path, "plain content\r\n"));
            const OpenFileOutcome opened = coord.open_file_from_wide_path(path);
            REQUIRE(opened.status == OpenFileStatus::Ok);
            txt_ids.push_back(opened.note_id);
        }
    }
    REQUIRE(coord.store().notes().size() == 64u);

    MainWindow main_win{coord};
    REQUIRE(main_win.create(::GetModuleHandleW(nullptr), 0, false));
    REQUIRE(main_win.hwnd() != nullptr);
    CHECK_EQ(::IsWindowVisible(main_win.hwnd()), FALSE);

    // Warm up all 3 note types (including lazy RICHEDIT50W init on empty temp note), inline
    // rename, tooltip arming, and collapse/expand before recording handle baselines.
    LONG expanded_lp_x = 0;
    LONG collapsed_lp_x = 0;
    const std::array<NoteId, 3> warmup_ids = {md_ids[0], txt_ids[0], temp_ids[0]};
    for (std::size_t w = 0; w < warmup_ids.size(); ++w) {
        main_win.select_note(warmup_ids[w]);
        ::SetWindowTextW(main_win.search_edit_hwnd(), (w % 2 == 0) ? L"note" : L"");
        if (w == 2) {
            main_win.begin_inline_rename(warmup_ids[w]);
        }
        const RECT lp_btn = main_win.note_pane().left_panel_button_rect_px();
        ::SendMessageW(main_win.hwnd(), WM_MOUSEMOVE, 0,
                       MAKELPARAM((lp_btn.left + lp_btn.right) / 2,
                                  (lp_btn.top + lp_btn.bottom) / 2));
        REQUIRE(main_win.handle_shortcut('B', true, false));
        collapsed_lp_x = main_win.note_pane().left_panel_button_rect_px().left;
        REQUIRE(main_win.handle_shortcut('B', true, false));
        expanded_lp_x = main_win.note_pane().left_panel_button_rect_px().left;
    }
    REQUIRE(!main_win.is_left_panel_collapsed());
    CHECK(collapsed_lp_x < expanded_lp_x - 100L);

    const DWORD gdi_warmup = count_gdi_objects();
    const DWORD user_warmup = count_user_objects();
    const LONG_PTR ws_visible_mask = static_cast<LONG_PTR>(WS_VISIBLE);

    for (int cycle = 0; cycle < 8; ++cycle) {
        const int slot = cycle % 3;
        NoteId active_id = pin_notes::core::kInvalidNoteId;
        bool is_temp = false;
        bool expect_chapters = false;
        if (slot == 0) {
            active_id = md_ids[static_cast<std::size_t>(cycle / 3) % md_ids.size()];
            expect_chapters = true;
        } else if (slot == 1) {
            active_id = txt_ids[static_cast<std::size_t>(cycle / 3) % txt_ids.size()];
            expect_chapters = false;
        } else {
            active_id = temp_ids[static_cast<std::size_t>(cycle / 3) % temp_ids.size()];
            is_temp = true;
            expect_chapters = true;
        }

        main_win.select_note(active_id);
        const wchar_t* query = (cycle % 2 == 0) ? L"note" : L"";
        ::SetWindowTextW(main_win.search_edit_hwnd(), query);

        if (is_temp) {
            main_win.begin_inline_rename(active_id);
            CHECK(main_win.rename_edit_hwnd() != nullptr);
        }

        const RECT lp_btn = main_win.note_pane().left_panel_button_rect_px();
        const int hover_x = static_cast<int>((lp_btn.left + lp_btn.right) / 2);
        const int hover_y = static_cast<int>((lp_btn.top + lp_btn.bottom) / 2);
        ::SendMessageW(main_win.hwnd(), WM_MOUSEMOVE, 0, MAKELPARAM(hover_x, hover_y));
        CHECK(main_win.info_tip().is_timer_armed());

        // Collapse via Ctrl+B.
        CHECK(main_win.handle_shortcut('B', true, false));
        CHECK(main_win.is_left_panel_collapsed());
        CHECK_EQ(main_win.note_pane().left_panel_button_rect_px().left, collapsed_lp_x);
        CHECK_EQ(::GetWindowLongPtrW(main_win.search_edit_hwnd(), GWL_STYLE) & ws_visible_mask,
                 LONG_PTR{0});
        CHECK(!main_win.info_tip().is_shown());
        CHECK(!main_win.info_tip().is_timer_armed());
        CHECK(main_win.rename_edit_hwnd() == nullptr);
        CHECK(main_win.capture_window_state().left_panel_collapsed);
        CHECK(!main_win.note_pane().left_panel_visible());
        CHECK_EQ(main_win.note_pane().shows_chapters_panel(coord.store()), expect_chapters);

        // Expand via Ctrl+B.
        CHECK(main_win.handle_shortcut('B', true, false));
        CHECK(!main_win.is_left_panel_collapsed());
        CHECK_EQ(main_win.note_pane().left_panel_button_rect_px().left, expanded_lp_x);
        CHECK((::GetWindowLongPtrW(main_win.search_edit_hwnd(), GWL_STYLE) & ws_visible_mask) !=
              LONG_PTR{0});
    }

    CHECK_EQ(::IsWindowVisible(main_win.hwnd()), FALSE);
    const DWORD gdi_after_churn = count_gdi_objects();
    const DWORD user_after_churn = count_user_objects();
    CHECK(gdi_after_churn <= gdi_warmup);
    CHECK(user_after_churn <= user_warmup);

    main_win.destroy();
    CHECK(main_win.hwnd() == nullptr);
    CHECK(count_gdi_objects() <= gdi_warmup);
    CHECK(count_user_objects() <= user_warmup);
}
