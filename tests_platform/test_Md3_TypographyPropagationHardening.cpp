#include "TestFramework.hpp"
#include "PlatformTestHelpers.hpp"

#include "core/LayoutModel.hpp"
#include "core/MarkdownParser.hpp"
#include "core/NoteStore.hpp"
#include "core/NoteTypes.hpp"
#include "core/SessionPersistence.hpp"
#include "platform/AppPaths.hpp"
#include "platform/TrayController.hpp"
#include "platform/Win32Handles.hpp"
#include "ui/AppCoordinator.hpp"
#include "ui/FontLoader.hpp"
#include "ui/MainWindow.hpp"
#include "ui/MarkdownRenderer.hpp"
#include "ui/NoteEditorHost.hpp"
#include "ui/NotePaneView.hpp"
#include "ui/PopOutWindow.hpp"
#include "ui/Theme.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d2d1.h>
#include <dwrite.h>
#include <richedit.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace pin_notes {
namespace {

class OffscreenDib {
public:
    OffscreenDib(int width, int height) noexcept {
        if (width <= 0 || height <= 0) {
            return;
        }
        dc_.reset(::CreateCompatibleDC(nullptr));
        if (!dc_) {
            return;
        }
        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = width;
        bmi.bmiHeader.biHeight = -height;  // Top-down 32bpp BGRA DIB for Direct2D BindDC
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;

        void* bits = nullptr;
        bitmap_.reset(::CreateDIBSection(dc_.get(), &bmi, DIB_RGB_COLORS, &bits, nullptr, 0));
        if (!bitmap_ || bits == nullptr) {
            bitmap_.reset();
            dc_.reset();
            return;
        }
        old_bitmap_ = ::SelectObject(dc_.get(), bitmap_.get());
        if (old_bitmap_ == nullptr || old_bitmap_ == HGDI_ERROR) {
            old_bitmap_ = nullptr;
            bitmap_.reset();
            dc_.reset();
        }
    }

    ~OffscreenDib() noexcept {
        if (dc_ && old_bitmap_ != nullptr) {
            ::SelectObject(dc_.get(), old_bitmap_);
            old_bitmap_ = nullptr;
        }
    }

    OffscreenDib(const OffscreenDib&) = delete;
    OffscreenDib& operator=(const OffscreenDib&) = delete;
    OffscreenDib(OffscreenDib&&) = delete;
    OffscreenDib& operator=(OffscreenDib&&) = delete;

    bool valid() const noexcept { return static_cast<bool>(dc_) && static_cast<bool>(bitmap_); }
    HDC dc() const noexcept { return dc_.get(); }

private:
    platform::UniqueMemoryDc dc_{};
    platform::UniqueGdiObject<HBITMAP> bitmap_{};
    HGDIOBJ old_bitmap_ = nullptr;
};

int query_hfont_abs_height(HFONT font) noexcept {
    if (font == nullptr) {
        return 0;
    }
    LOGFONTW lf{};
    if (::GetObjectW(font, sizeof(lf), &lf) != static_cast<int>(sizeof(lf))) {
        return 0;
    }
    const long h = lf.lfHeight;
    return static_cast<int>(h < 0 ? -h : h);
}

float query_dwrite_font_size_at(IDWriteTextLayout* layout, UINT32 pos) noexcept {
    if (layout == nullptr) {
        return -1.0f;
    }
    float size = -1.0f;
    DWRITE_TEXT_RANGE range{};
    const HRESULT hr = layout->GetFontSize(pos, &size, &range);
    return SUCCEEDED(hr) ? size : -1.0f;
}

float query_dwrite_second_run_font_size(IDWriteTextLayout* layout) noexcept {
    if (layout == nullptr) {
        return -1.0f;
    }
    float first_size = -1.0f;
    DWRITE_TEXT_RANGE first_range{};
    if (FAILED(layout->GetFontSize(0u, &first_size, &first_range)) || first_range.length == 0u) {
        return -1.0f;
    }
    const UINT32 second_pos = first_range.startPosition + first_range.length;
    return query_dwrite_font_size_at(layout, second_pos);
}

int find_checked_font_preset_in_view_menu(HMENU view_menu) noexcept {
    if (view_menu == nullptr) {
        return -1;
    }
    HMENU font_sub = ::GetSubMenu(view_menu, 0);
    if (font_sub == nullptr) {
        return -1;
    }
    const int count = ::GetMenuItemCount(font_sub);
    if (count != static_cast<int>(core::kViewerFontSizePresetsDip.size())) {
        return -1;
    }
    int checked_preset = -1;
    int checked_count = 0;
    for (int i = 0; i < count; ++i) {
        MENUITEMINFOW mii{};
        mii.cbSize = sizeof(mii);
        mii.fMask = MIIM_STATE | MIIM_ID;
        if (::GetMenuItemInfoW(font_sub, static_cast<UINT>(i), TRUE, &mii) == FALSE) {
            return -1;
        }
        if ((mii.fState & MFS_CHECKED) != 0u) {
            ++checked_count;
            checked_preset = core::kViewerFontSizePresetsDip[static_cast<std::size_t>(i)];
        }
    }
    return (checked_count == 1) ? checked_preset : -1;
}

struct TypographySnapshot {
    std::array<float, 6> headings{};
    float body = 0.0f;
    float body_inline_code = 0.0f;
    float h1_inline_code = 0.0f;
    float fenced_code = 0.0f;
    float checkbox_w = 0.0f;
    float checkbox_h = 0.0f;
    float content_height_dip = 0.0f;
    int hfont_abs_height = 0;
};

TypographySnapshot capture_md_snapshot(const ui::NotePaneView& pane) noexcept {
    TypographySnapshot snap{};
    const ui::ViewLayout& layout = pane.view_layout();
    snap.content_height_dip = layout.content_height_dip;
    snap.hfont_abs_height = query_hfont_abs_height(pane.editor_host().font_handle());
    if (layout.blocks.size() < 9u) {
        return snap;
    }
    for (std::size_t i = 0; i < 6u; ++i) {
        snap.headings[i] = query_dwrite_font_size_at(layout.blocks[i].text_layout.get(), 0u);
    }
    snap.h1_inline_code = query_dwrite_second_run_font_size(layout.blocks[0].text_layout.get());
    snap.body = query_dwrite_font_size_at(layout.blocks[6].text_layout.get(), 0u);
    snap.body_inline_code = query_dwrite_second_run_font_size(layout.blocks[6].text_layout.get());
    snap.checkbox_w = layout.blocks[7].checkbox_rect.width;
    snap.checkbox_h = layout.blocks[7].checkbox_rect.height;
    snap.fenced_code = query_dwrite_font_size_at(layout.blocks[8].text_layout.get(), 0u);
    return snap;
}

void check_snapshot_matches(test::TestContext& _ctx,
                            const TypographySnapshot& actual,
                            const TypographySnapshot& expected) {
    for (std::size_t i = 0; i < 6u; ++i) {
        const float act_h = actual.headings[i];
        const float exp_h = expected.headings[i];
        CHECK_EQ(act_h, exp_h);
    }
    CHECK_EQ(actual.body, expected.body);
    CHECK_EQ(actual.body_inline_code, expected.body_inline_code);
    CHECK_EQ(actual.h1_inline_code, expected.h1_inline_code);
    CHECK_EQ(actual.fenced_code, expected.fenced_code);
    CHECK_EQ(actual.checkbox_w, expected.checkbox_w);
    CHECK_EQ(actual.checkbox_h, expected.checkbox_h);
    CHECK_EQ(actual.content_height_dip, expected.content_height_dip);
    CHECK_EQ(actual.hfont_abs_height, expected.hfont_abs_height);
}

std::string make_25_line_plain_text() {
    std::string body;
    body.reserve(25u * 32u);
    for (int i = 1; i <= 25; ++i) {
        body += "Plain line ";
        if (i < 10) {
            body.push_back('0');
        }
        body += std::to_string(i);
        body += ": sample text\r\n";
    }
    return body;
}

struct SoakResult {
    bool ok = false;
    int final_preset = 0;
    float mw_content_height_dip = 0.0f;
    float pop_content_height_dip = 0.0f;
    std::string session_ini;
};

SoakResult run_preset_cycling_soak(test::TestContext& _ctx) {
    SoakResult out{};
    std::map<std::string, std::string> mem_files;

    ui::CoordinatorServices services{};
    services.enable_tray = false;
    services.enable_file_watcher = false;
    services.session_io.read_bytes = [&mem_files](std::string_view rel_path)
        -> std::optional<std::string> {
        const auto it = mem_files.find(std::string(rel_path));
        if (it == mem_files.end()) {
            return std::nullopt;
        }
        return it->second;
    };
    services.session_io.write_atomic = [&mem_files](std::string_view rel_path,
                                                    std::string_view bytes) -> bool {
        mem_files[std::string(rel_path)] = std::string(bytes);
        return true;
    };
    services.session_io.remove = [&mem_files](std::string_view rel_path) -> bool {
        return mem_files.erase(std::string(rel_path)) > 0u;
    };

    ui::AppCoordinator coord(std::move(services));
    if (!coord.init_graphics()) {
        CHECK(false);
        return out;
    }
    (void)coord.load_and_hydrate_session();
    const core::NoteId md_id = coord.active_note_id();
    if (md_id == core::kInvalidNoteId) {
        CHECK(false);
        return out;
    }

    const std::string md_body =
        "# H1 `c1`\r\n\r\n"
        "## H2\r\n\r\n"
        "### H3\r\n\r\n"
        "#### H4\r\n\r\n"
        "##### H5\r\n\r\n"
        "###### H6\r\n\r\n"
        "Body `code`\r\n\r\n"
        "- [ ] Task\r\n\r\n"
        "```cpp\n"
        "int x=1;\n"
        "```\r\n";
    CHECK(coord.edit_note_body(md_id, md_body) > 0u);
    CHECK(coord.flush_pending_temp_saves());

    ui::MainWindow mw(coord);
    if (!mw.create(::GetModuleHandleW(nullptr), 0, false)) {
        CHECK(false);
        return out;
    }
    mw.select_note(md_id);
    mw.note_pane().set_edit_mode(coord.store(), false);

    ui::PopOutWindow* pop = coord.open_or_focus_popout(md_id, nullptr, false);
    if (pop == nullptr) {
        CHECK(false);
        coord.close_all_popouts();
        mw.destroy();
        return out;
    }
    pop->note_pane().set_edit_mode(coord.store(), false);

    OffscreenDib dib(960, 640);
    if (!dib.valid()) {
        CHECK(false);
        coord.close_all_popouts();
        mw.destroy();
        return out;
    }

    // Warm up caches, DC render targets, and RICHEDIT50W per-size GDI font cache across the full
    // preset range before recording baseline metrics & GR_GDIOBJECTS count.
    mw.paint_to_dc(dib.dc());
    pop->paint_to_dc(dib.dc());

    constexpr std::array<int, 10> kSweepSteps = {13, 14, 16, 18, 20, 18, 16, 14, 13, 12};
    for (int preset : kSweepSteps) {
        CHECK(coord.set_viewer_font_size_dip(preset));
        if (preset == 20 || preset == 12) {
            mw.paint_to_dc(dib.dc());
            pop->paint_to_dc(dib.dc());
        }
    }

    CHECK_EQ(mw.note_pane().view_layout().blocks.size(), static_cast<std::size_t>(9));
    CHECK_EQ(pop->note_pane().view_layout().blocks.size(), static_cast<std::size_t>(9));

    const TypographySnapshot mw_base = capture_md_snapshot(mw.note_pane());
    const TypographySnapshot pop_base = capture_md_snapshot(pop->note_pane());
    const DWORD gdi_before = ::GetGuiResources(::GetCurrentProcess(), GR_GDIOBJECTS);

    constexpr std::array<float, 6> kBaseHeadings = {18.0f, 16.0f, 14.0f, 13.0f, 12.0f, 12.0f};
    for (std::size_t i = 0; i < 6u; ++i) {
        const float mw_h = mw_base.headings[i];
        const float pop_h = pop_base.headings[i];
        const float exp_h = kBaseHeadings[i];
        CHECK_EQ(mw_h, exp_h);
        CHECK_EQ(pop_h, exp_h);
    }
    CHECK_EQ(mw_base.body, 12.0f);
    CHECK_EQ(mw_base.body_inline_code, 11.0f);
    CHECK_EQ(mw_base.h1_inline_code, 15.75f);
    CHECK_EQ(mw_base.fenced_code, 12.0f);
    CHECK_EQ(mw_base.checkbox_w, 12.0f);
    CHECK_EQ(mw_base.checkbox_h, 12.0f);
    CHECK_EQ(mw_base.hfont_abs_height, 12);

    for (int sweep = 0; sweep < 10; ++sweep) {
        for (int preset : kSweepSteps) {
            CHECK(coord.set_viewer_font_size_dip(preset));
            CHECK_EQ(::IsWindowVisible(mw.hwnd()), FALSE);
            CHECK_EQ(::IsWindowVisible(pop->hwnd()), FALSE);
            if (preset == 20 || preset == 12) {
                mw.paint_to_dc(dib.dc());
                pop->paint_to_dc(dib.dc());
            }
        }
    }

    const TypographySnapshot mw_after = capture_md_snapshot(mw.note_pane());
    const TypographySnapshot pop_after = capture_md_snapshot(pop->note_pane());
    const DWORD gdi_after = ::GetGuiResources(::GetCurrentProcess(), GR_GDIOBJECTS);

    check_snapshot_matches(_ctx, mw_after, mw_base);
    check_snapshot_matches(_ctx, pop_after, pop_base);
    CHECK_EQ(gdi_after, gdi_before);

    out.ok = true;
    out.final_preset = coord.viewer_font_size_dip();
    out.mw_content_height_dip = mw_after.content_height_dip;
    out.pop_content_height_dip = pop_after.content_height_dip;
    const auto ini_it = mem_files.find(std::string(core::kSessionManifestRelPath));
    if (ini_it != mem_files.end()) {
        out.session_ini = ini_it->second;
    }

    coord.close_all_popouts();
    mw.destroy();
    return out;
}

}  // namespace

TEST(Md3_TypographyHardening,
     AllSixPresetsPlainTextShrinkNonFiniteLoaderPoisonedThemeAndHighDpiEditor) {
    // Arrange
    auto dwrite = test_platform::create_dwrite_factory();
    REQUIRE(static_cast<bool>(dwrite));

    ui::FontLoader fonts{};
    (void)fonts.load_default(dwrite.get());

    // 1. Non-finite and sub-minimum clamps on FontLoader.
    const std::array<float, 6> invalid_sizes = {
        std::numeric_limits<float>::quiet_NaN(),
        -std::numeric_limits<float>::infinity(),
        std::numeric_limits<float>::infinity(),
        -0.0f,
        0.0f,
        11.99f,
    };
    for (float bad : invalid_sizes) {
        fonts.set_base_body_font_dip(bad);
        const float clamped = fonts.base_body_font_dip();
        CHECK(std::isfinite(clamped));
        CHECK_EQ(clamped, 12.0f);
    }

    // 2. Exact proportional scaling across all 6 presets.
    const std::string md_body =
        "# H1 `c1`\n\n"
        "## H2\n\n"
        "### H3\n\n"
        "#### H4\n\n"
        "##### H5\n\n"
        "###### H6\n\n"
        "Body `code` text\n\n"
        "- [ ] Task\n\n"
        "```cpp\n"
        "int x = 1;\n"
        "```\n";
    const core::ParsedDocument doc = core::parse_markdown(md_body, core::NoteFormat::Markdown);
    REQUIRE(doc.ok);
    REQUIRE(doc.blocks.size() == 9u);

    struct PresetExpectation {
        int dip = 12;
        std::array<float, 6> headings{};
        float body = 0.0f;
        float body_inline_code = 0.0f;
        float h1_inline_code = 0.0f;
        float fenced_code = 0.0f;
        float checkbox = 0.0f;
    };

    constexpr std::array<PresetExpectation, 6> kExpectations = {{
        {12, {18.0f, 16.0f, 14.0f, 13.0f, 12.0f, 12.0f}, 12.0f, 11.0f,   15.75f,  12.0f, 12.0f},
        {13, {20.0f, 17.0f, 15.0f, 14.0f, 13.0f, 13.0f}, 13.0f, 11.375f, 17.5f,   13.0f, 12.0f},
        {14, {21.0f, 19.0f, 16.0f, 15.0f, 14.0f, 14.0f}, 14.0f, 12.25f,  18.375f, 14.0f, 13.0f},
        {16, {24.0f, 21.0f, 19.0f, 17.0f, 16.0f, 16.0f}, 16.0f, 14.0f,   21.0f,   16.0f, 14.0f},
        {18, {27.0f, 24.0f, 21.0f, 20.0f, 18.0f, 18.0f}, 18.0f, 15.75f,  23.625f, 18.0f, 16.0f},
        {20, {30.0f, 27.0f, 23.0f, 22.0f, 20.0f, 20.0f}, 20.0f, 17.5f,   26.25f,  20.0f, 18.0f},
    }};

    const ui::MarkdownRenderer renderer(dwrite.get(), &fonts, &ui::default_win98_theme());
    for (const PresetExpectation& exp : kExpectations) {
        fonts.set_base_body_font_dip(static_cast<float>(exp.dip));
        const ui::ViewLayout layout =
            renderer.build_layout(doc, core::NoteFormat::Markdown, md_body, 640.0f);
        REQUIRE(layout.blocks.size() == 9u);

        for (std::size_t h = 0; h < 6u; ++h) {
            const float actual_h = query_dwrite_font_size_at(layout.blocks[h].text_layout.get(), 0u);
            const float expected_h = exp.headings[h];
            CHECK_EQ(actual_h, expected_h);
        }
        CHECK_EQ(query_dwrite_second_run_font_size(layout.blocks[0].text_layout.get()),
                 exp.h1_inline_code);
        CHECK_EQ(query_dwrite_font_size_at(layout.blocks[6].text_layout.get(), 0u), exp.body);
        CHECK_EQ(query_dwrite_second_run_font_size(layout.blocks[6].text_layout.get()),
                 exp.body_inline_code);
        CHECK_EQ(layout.blocks[7].checkbox_rect.width, exp.checkbox);
        CHECK_EQ(layout.blocks[7].checkbox_rect.height, exp.checkbox);
        CHECK_EQ(query_dwrite_font_size_at(layout.blocks[8].text_layout.get(), 0u), exp.fenced_code);
    }

    // 3. Poisoned custom Theme values must fall back safely without NaN or collapse.
    ui::Theme poisoned = ui::default_win98_theme();
    poisoned.typography.base_body_dip = std::numeric_limits<float>::quiet_NaN();
    poisoned.typography.code_dip = -1.0f;
    poisoned.typography.inline_code_dip = 0.0f;
    poisoned.typography.heading_dips[0] = std::numeric_limits<float>::quiet_NaN();
    fonts.set_base_body_font_dip(12.0f);

    const ui::MarkdownRenderer poisoned_renderer(dwrite.get(), &fonts, &poisoned);
    const ui::ViewLayout poisoned_layout =
        poisoned_renderer.build_layout(doc, core::NoteFormat::Markdown, md_body, 640.0f);
    REQUIRE(poisoned_layout.blocks.size() == 9u);
    CHECK_EQ(query_dwrite_font_size_at(poisoned_layout.blocks[6].text_layout.get(), 0u), 12.0f);
    CHECK_EQ(query_dwrite_font_size_at(poisoned_layout.blocks[8].text_layout.get(), 0u), 12.0f);
    CHECK_EQ(query_dwrite_font_size_at(poisoned_layout.blocks[0].text_layout.get(), 0u), 12.0f);
    const float poisoned_inline =
        query_dwrite_second_run_font_size(poisoned_layout.blocks[6].text_layout.get());
    CHECK(std::isfinite(poisoned_inline));
    CHECK(poisoned_inline >= 10.5f && poisoned_inline <= 11.0f);

    // 4. PlainText (.txt) downward shrink (12 -> 20 -> 12) with zero upward ratchet.
    const std::string plain_body = "Line 1\r\nLine 2\r\n";
    const core::ParsedDocument plain_doc =
        core::parse_markdown(plain_body, core::NoteFormat::PlainText);
    const std::array<float, 3> plain_steps = {12.0f, 20.0f, 12.0f};
    for (float step_dip : plain_steps) {
        fonts.set_base_body_font_dip(step_dip);
        const ui::ViewLayout plain_layout =
            renderer.build_layout(plain_doc, core::NoteFormat::PlainText, plain_body, 640.0f);
        REQUIRE(plain_layout.blocks.size() == 1u);
        CHECK_EQ(query_dwrite_font_size_at(plain_layout.blocks[0].text_layout.get(), 0u), step_dip);
    }

    // 5. High-DPI monospace NoteEditorHost preserves undo, selection, and edit callback count.
    struct DpiCase {
        float scale = 1.0f;
        std::array<int, 3> expected_px{};
    };
    constexpr std::array<DpiCase, 2> kDpiCases = {{
        {1.5f, {18, 30, 18}},
        {2.0f, {24, 40, 24}},
    }};
    constexpr std::array<int, 3> kEditorSteps = {12, 20, 12};

    for (const DpiCase& dpi_case : kDpiCases) {
        fonts.set_base_body_font_dip(12.0f);
        test_platform::ScopedHiddenWindow host(L"Md3_EditorHost");
        REQUIRE(host.valid());

        ui::NoteEditorHost editor{};
        REQUIRE(editor.create(host.hwnd(), &fonts, &ui::default_win98_theme(), dpi_case.scale,
                              ui::kDefaultEditorControlId, true));
        editor.set_bounds(RECT{0, 0, 480, 320});

        int edit_cb_count = 0;
        std::uint64_t rev_counter = 1;
        editor.set_edit_callback([&](core::NoteId, std::string) -> std::uint64_t {
            ++edit_cb_count;
            return ++rev_counter;
        });

        core::NoteRecord txt_rec{};
        txt_rec.id = 42;
        txt_rec.kind = core::NoteKind::Opened;
        txt_rec.title = "sample.txt";
        txt_rec.display_path = "C:\\temp\\sample.txt";
        txt_rec.body = "Hello plain text\r\nSecond line\r\n";
        txt_rec.line_ending = core::LineEnding::Crlf;
        txt_rec.content_revision = 1;
        REQUIRE(editor.load_note(txt_rec));

        CHARRANGE insert_at{0, 0};
        ::SendMessageW(editor.hwnd(), EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&insert_at));
        ::SendMessageW(editor.hwnd(), EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(L"XYZ "));
        CHECK(editor.handle_command(MAKEWPARAM(editor.control_id(), EN_CHANGE),
                                    reinterpret_cast<LPARAM>(editor.hwnd())));
        CHECK(editor.can_undo());

        CHARRANGE sel_target{1, 5};
        ::SendMessageW(editor.hwnd(), EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&sel_target));
        const int cb_before = edit_cb_count;

        for (std::size_t i = 0; i < kEditorSteps.size(); ++i) {
            fonts.set_base_body_font_dip(static_cast<float>(kEditorSteps[i]));
            editor.refresh_font();

            const int actual_px = query_hfont_abs_height(editor.font_handle());
            const int expected_px = dpi_case.expected_px[i];
            CHECK_EQ(actual_px, expected_px);
            CHECK(!editor.handle_command(MAKEWPARAM(editor.control_id(), EN_CHANGE),
                                         reinterpret_cast<LPARAM>(editor.hwnd())));
            CHECK_EQ(edit_cb_count, cb_before);
            CHECK(editor.can_undo());

            CHARRANGE sel_actual{};
            ::SendMessageW(editor.hwnd(), EM_EXGETSEL, 0, reinterpret_cast<LPARAM>(&sel_actual));
            CHECK_EQ(sel_actual.cpMin, static_cast<LONG>(1));
            CHECK_EQ(sel_actual.cpMax, static_cast<LONG>(5));

            const auto read_back = editor.try_read_cr_text_utf8();
            CHECK(read_back.has_value());
        }

        editor.destroy();
    }
}

TEST(Md3_TypographyHardening,
     SetViewerFontSizeIdempotencyDiskChurnPlainTextAndSilentTrayFanOut) {
    // Arrange
    test_platform::ScopedTempDir tmp(L"Md3_FanOut");
    REQUIRE(tmp.valid());

    int manifest_writes = 0;
    core::SessionIO base_io = platform::make_session_io(tmp.path());
    ui::CoordinatorServices services{};
    services.enable_tray = false;
    services.enable_file_watcher = false;
    services.session_io.read_bytes = base_io.read_bytes;
    services.session_io.remove = base_io.remove;
    services.session_io.write_atomic = [&](std::string_view rel_path, std::string_view bytes) {
        if (rel_path == core::kSessionManifestRelPath) {
            ++manifest_writes;
        }
        return base_io.write_atomic(rel_path, bytes);
    };

    ui::AppCoordinator coord(std::move(services));
    REQUIRE(coord.init_graphics());
    (void)coord.load_and_hydrate_session();
    const core::NoteId md_id = coord.active_note_id();
    REQUIRE(md_id != core::kInvalidNoteId);

    const std::wstring txt_path = tmp.path() + L"\\plain.txt";
    const std::string txt_body = make_25_line_plain_text();
    REQUIRE(test_platform::write_file_bytes(txt_path, txt_body));

    const ui::OpenFileOutcome opened = coord.open_file_from_wide_path(txt_path);
    REQUIRE(opened.status == ui::OpenFileStatus::Ok);
    const core::NoteId txt_id = opened.note_id;

    REQUIRE(coord.edit_note_body(md_id, "# H1 `c`\r\n\r\nBody `x`\r\n\r\n- [ ] Task\r\n") > 0u);
    CHECK(coord.flush_pending_temp_saves());
    CHECK(!coord.has_pending_temp_saves());

    const core::NoteRecord* txt_before = coord.store().find(txt_id);
    const core::NoteRecord* md_before = coord.store().find(md_id);
    REQUIRE(txt_before != nullptr && md_before != nullptr);
    const std::uint64_t txt_rev_before = txt_before->content_revision;
    const bool txt_dirty_before = txt_before->sync.dirty;
    const std::uint64_t md_rev_before = md_before->content_revision;
    const bool md_dirty_before = md_before->sync.dirty;

    ui::MainWindow mw(coord);
    REQUIRE(mw.create(::GetModuleHandleW(nullptr), 0, false));
    mw.select_note(txt_id);
    mw.note_pane().set_edit_mode(coord.store(), false);

    ui::PopOutWindow* pop = coord.open_or_focus_popout(md_id, nullptr, false);
    REQUIRE(pop != nullptr);
    pop->note_pane().set_edit_mode(coord.store(), true);

    OffscreenDib dib(960, 640);
    REQUIRE(dib.valid());
    mw.paint_to_dc(dib.dc());
    pop->paint_to_dc(dib.dc());

    // Act & Assert — Step 5: idempotent no-ops at lower clamp (12px).
    manifest_writes = 0;
    CHECK(!coord.set_viewer_font_size_dip(12));
    CHECK(!coord.step_viewer_font_size(-1));
    CHECK_EQ(manifest_writes, 0);
    CHECK_EQ(coord.viewer_font_size_dip(), 12);

    // Step 6: fan-out to 20px, then idempotent no-ops at upper clamp (20px).
    CHECK(coord.set_viewer_font_size_dip(20));
    mw.paint_to_dc(dib.dc());
    pop->paint_to_dc(dib.dc());
    CHECK_EQ(manifest_writes, 1);
    CHECK_EQ(::IsWindowVisible(mw.hwnd()), FALSE);
    CHECK_EQ(::IsWindowVisible(pop->hwnd()), FALSE);

    REQUIRE(mw.note_pane().view_layout().blocks.size() == 1u);
    CHECK_EQ(query_dwrite_font_size_at(mw.note_pane().view_layout().blocks[0].text_layout.get(), 0u),
             20.0f);
    CHECK_EQ(query_hfont_abs_height(mw.note_pane().editor_host().font_handle()), 20);
    CHECK_EQ(query_hfont_abs_height(pop->note_pane().editor_host().font_handle()), 20);

    CHECK(!coord.set_viewer_font_size_dip(20));
    CHECK(!coord.step_viewer_font_size(1));
    CHECK_EQ(manifest_writes, 1);

    // Step 7: midpoint normalization (15 -> 14) is a zero-churn no-op when already at 14.
    CHECK(coord.set_viewer_font_size_dip(14));
    CHECK_EQ(manifest_writes, 2);
    CHECK(!coord.set_viewer_font_size_dip(15));
    CHECK_EQ(manifest_writes, 2);
    CHECK_EQ(coord.viewer_font_size_dip(), 14);

    // Step 8: toggle pop-out Edit -> View and shrink back to 12px.
    pop->note_pane().set_edit_mode(coord.store(), false);
    CHECK(coord.set_viewer_font_size_dip(12));
    mw.paint_to_dc(dib.dc());
    pop->paint_to_dc(dib.dc());
    CHECK_EQ(manifest_writes, 3);
    CHECK_EQ(::IsWindowVisible(mw.hwnd()), FALSE);
    CHECK_EQ(::IsWindowVisible(pop->hwnd()), FALSE);

    REQUIRE(mw.note_pane().view_layout().blocks.size() == 1u);
    CHECK_EQ(query_dwrite_font_size_at(mw.note_pane().view_layout().blocks[0].text_layout.get(), 0u),
             12.0f);
    CHECK_EQ(query_hfont_abs_height(mw.note_pane().editor_host().font_handle()), 12);

    REQUIRE(pop->note_pane().view_layout().blocks.size() == 3u);
    CHECK_EQ(
        query_dwrite_font_size_at(pop->note_pane().view_layout().blocks[0].text_layout.get(), 0u),
        18.0f);
    CHECK_EQ(
        query_dwrite_font_size_at(pop->note_pane().view_layout().blocks[1].text_layout.get(), 0u),
        12.0f);
    CHECK_EQ(query_hfont_abs_height(pop->note_pane().editor_host().font_handle()), 12);

    const core::NoteRecord* txt_after = coord.store().find(txt_id);
    const core::NoteRecord* md_after = coord.store().find(md_id);
    REQUIRE(txt_after != nullptr && md_after != nullptr);
    CHECK_EQ(txt_after->content_revision, txt_rev_before);
    CHECK_EQ(txt_after->sync.dirty, txt_dirty_before);
    CHECK_EQ(md_after->content_revision, md_rev_before);
    CHECK_EQ(md_after->sync.dirty, md_dirty_before);

    // Step 9: MainWindow Edit Mode on .txt preserves EM_GETRECT, selection, undo, and revision.
    mw.note_pane().set_edit_mode(coord.store(), true);
    CHECK(mw.note_pane().is_edit_mode());
    HWND ed_hwnd = mw.note_pane().editor_host().hwnd();
    REQUIRE(ed_hwnd != nullptr);

    CHARRANGE insert_at{0, 0};
    ::SendMessageW(ed_hwnd, EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&insert_at));
    ::SendMessageW(ed_hwnd, EM_REPLACESEL, TRUE, reinterpret_cast<LPARAM>(L"EDITED "));
    CHECK(mw.note_pane().editor_host().can_undo());

    CHARRANGE sel_target{2, 9};
    ::SendMessageW(ed_hwnd, EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&sel_target));
    RECT rect_baseline{};
    ::SendMessageW(ed_hwnd, EM_GETRECT, 0, reinterpret_cast<LPARAM>(&rect_baseline));
    const core::NoteRecord* txt_edited = coord.store().find(txt_id);
    REQUIRE(txt_edited != nullptr);
    const std::uint64_t rev_edited = txt_edited->content_revision;

    CHECK(coord.set_viewer_font_size_dip(20));
    CHECK(coord.set_viewer_font_size_dip(12));

    RECT rect_after{};
    ::SendMessageW(ed_hwnd, EM_GETRECT, 0, reinterpret_cast<LPARAM>(&rect_after));
    CHECK_EQ(rect_after.left, rect_baseline.left);
    CHECK_EQ(rect_after.top, rect_baseline.top);
    CHECK_EQ(rect_after.right, rect_baseline.right);
    CHECK_EQ(rect_after.bottom, rect_baseline.bottom);

    CHARRANGE sel_after{};
    ::SendMessageW(ed_hwnd, EM_EXGETSEL, 0, reinterpret_cast<LPARAM>(&sel_after));
    CHECK_EQ(sel_after.cpMin, static_cast<LONG>(2));
    CHECK_EQ(sel_after.cpMax, static_cast<LONG>(9));
    CHECK(mw.note_pane().editor_host().can_undo());

    const core::NoteRecord* txt_step9_after = coord.store().find(txt_id);
    REQUIRE(txt_step9_after != nullptr);
    CHECK_EQ(txt_step9_after->content_revision, rev_edited);
    CHECK_EQ(::IsWindowVisible(mw.hwnd()), FALSE);

    coord.close_all_popouts();
    mw.destroy();
}

TEST(Md3_TypographyHardening, HydrateSessionNotesRefreshesLiveMainWindowEditModeTypography) {
    // Arrange
    test_platform::ScopedTempDir tmp(L"Md3_Hydrate");
    REQUIRE(tmp.valid());

    ui::CoordinatorServices services{};
    services.session_io = platform::make_session_io(tmp.path());
    services.enable_tray = false;
    services.enable_file_watcher = false;

    ui::AppCoordinator coord(std::move(services));
    REQUIRE(coord.init_graphics());
    (void)coord.load_and_hydrate_session();
    CHECK_EQ(coord.viewer_font_size_dip(), 12);

    ui::MainWindow mw(coord);
    REQUIRE(mw.create(::GetModuleHandleW(nullptr), 0, false));
    REQUIRE(mw.note_pane().note_id() == static_cast<core::NoteId>(1));
    mw.note_pane().set_edit_mode(coord.store(), true);
    CHECK(mw.note_pane().is_edit_mode());
    CHECK_EQ(query_hfont_abs_height(mw.note_pane().editor_host().font_handle()), 12);

    core::SessionSnapshot snap2{};
    snap2.format_version = core::kSessionFormatVersion;
    snap2.next_note_id = 2;
    snap2.active_note_id = 1;
    snap2.viewer_font_size_dip = 20;

    core::NoteRecord reloaded{};
    reloaded.id = 1;
    reloaded.kind = core::NoteKind::Temporary;
    reloaded.title = "Reloaded.md";
    reloaded.body = "# Big\r\n";
    reloaded.line_ending = core::LineEnding::Crlf;
    reloaded.content_revision = 1;
    snap2.temp_notes.push_back(std::move(reloaded));

    // Act
    coord.hydrate_session_notes(snap2, nullptr, false);

    // Assert
    CHECK_EQ(coord.viewer_font_size_dip(), 20);
    CHECK_EQ(coord.font_loader().base_body_font_dip(), 20.0f);

    platform::UniqueHMenu view_menu = mw.build_view_menu();
    REQUIRE(static_cast<bool>(view_menu));
    CHECK_EQ(find_checked_font_preset_in_view_menu(view_menu.get()), 20);

    CHECK_EQ(query_hfont_abs_height(mw.note_pane().editor_host().font_handle()), 20);

    mw.select_note(1);
    CHECK_EQ(query_hfont_abs_height(mw.note_pane().editor_host().font_handle()), 20);
    CHECK_EQ(::IsWindowVisible(mw.hwnd()), FALSE);

    coord.close_all_popouts();
    mw.destroy();
}

TEST(Md3_TypographyHardening, PresetCyclingSoakZeroRatchetDriftZeroGdiLeakAndDeterminism) {
    // Act
    const SoakResult run1 = run_preset_cycling_soak(_ctx);
    const SoakResult run2 = run_preset_cycling_soak(_ctx);

    // Assert
    REQUIRE(run1.ok);
    REQUIRE(run2.ok);
    CHECK_EQ(run1.final_preset, 12);
    CHECK_EQ(run2.final_preset, run1.final_preset);
    CHECK_EQ(run2.mw_content_height_dip, run1.mw_content_height_dip);
    CHECK_EQ(run2.pop_content_height_dip, run1.pop_content_height_dip);
    CHECK(!run1.session_ini.empty());
    CHECK_EQ(run2.session_ini, run1.session_ini);
}

TEST(Md3_TypographyHardening, MarkdownRendererExtremeFiniteFontSizeStaysFinite) {
    // Arrange
    auto dwrite = test_platform::create_dwrite_factory();
    REQUIRE(static_cast<bool>(dwrite));

    ui::FontLoader fonts{};
    (void)fonts.load_default(dwrite.get());
    fonts.set_base_body_font_dip((std::numeric_limits<float>::max)());

    const std::string md_body =
        "# H1 `c1`\n\n"
        "## H2 `c2`\n\n"
        "### H3\n\n"
        "#### H4\n\n"
        "##### H5\n\n"
        "###### H6\n\n"
        "Body `inline` text\n\n"
        "- [ ] Task item\n\n"
        "```cpp\n"
        "int x = 1;\n"
        "```\n";
    const core::ParsedDocument doc = core::parse_markdown(md_body, core::NoteFormat::Markdown);
    REQUIRE(doc.ok);
    REQUIRE(doc.blocks.size() == 9u);

    // Act
    const ui::MarkdownRenderer renderer(dwrite.get(), &fonts, &ui::default_win98_theme());
    const ui::ViewLayout layout =
        renderer.build_layout(doc, core::NoteFormat::Markdown, md_body, 640.0f);

    // Assert — all block bounds, heading offsets, and total height remain strictly finite.
    REQUIRE(layout.blocks.size() == 9u);
    CHECK(std::isfinite(layout.content_height_dip));
    CHECK(layout.content_height_dip > 0.0f);
    for (const ui::LaidOutBlock& blk : layout.blocks) {
        CHECK(std::isfinite(blk.bounds.x));
        CHECK(std::isfinite(blk.bounds.y));
        CHECK(std::isfinite(blk.bounds.width));
        CHECK(std::isfinite(blk.bounds.height));
        CHECK(blk.bounds.height > 0.0f);
        for (const core::RectDip& pill : blk.inline_code_rects) {
            CHECK(std::isfinite(pill.x));
            CHECK(std::isfinite(pill.y));
            CHECK(std::isfinite(pill.width));
            CHECK(std::isfinite(pill.height));
        }
    }
    for (float hy : layout.heading_y_offsets) {
        CHECK(std::isfinite(hy));
    }
}

TEST(Md3_TypographyHardening, ColdBootSessionReloadAndFreshPopOutHonorNonDefaultPreset) {
    // Arrange — Session 1 persists viewer.font_size_dip=18 and two notes.
    test_platform::ScopedTempDir tmp(L"Md3_ColdBoot");
    REQUIRE(tmp.valid());

    core::NoteId note1 = core::kInvalidNoteId;
    core::NoteId note2 = core::kInvalidNoteId;
    {
        ui::CoordinatorServices svc1{};
        svc1.session_io = platform::make_session_io(tmp.path());
        svc1.enable_tray = false;
        svc1.enable_file_watcher = false;

        ui::AppCoordinator coord1(std::move(svc1));
        REQUIRE(coord1.init_graphics());
        (void)coord1.load_and_hydrate_session();
        note1 = coord1.active_note_id();
        REQUIRE(note1 != core::kInvalidNoteId);
        REQUIRE(coord1.edit_note_body(note1, "# First\r\n\r\nBody one\r\n") > 0u);

        note2 = coord1.create_temporary_note();
        REQUIRE(note2 != core::kInvalidNoteId);
        REQUIRE(coord1.edit_note_body(note2, "# Second\r\n\r\nBody two\r\n") > 0u);
        REQUIRE(coord1.flush_pending_temp_saves());
        CHECK(coord1.set_viewer_font_size_dip(18));
        CHECK_EQ(coord1.viewer_font_size_dip(), 18);
    }

    // Act — Session 2 cold-boots from disk and opens hidden MainWindow + PopOutWindow #1.
    ui::CoordinatorServices svc2{};
    svc2.session_io = platform::make_session_io(tmp.path());
    svc2.enable_tray = false;
    svc2.enable_file_watcher = false;

    ui::AppCoordinator coord2(std::move(svc2));
    REQUIRE(coord2.init_graphics());
    const core::SessionLoadResult loaded = coord2.load_and_hydrate_session();
    CHECK_EQ(loaded.status, core::SessionLoadStatus::Ok);
    CHECK_EQ(coord2.viewer_font_size_dip(), 18);

    ui::MainWindow mw(coord2);
    REQUIRE(mw.create(::GetModuleHandleW(nullptr), 0, false));
    mw.select_note(note1);
    mw.note_pane().set_edit_mode(coord2.store(), false);

    ui::PopOutWindow* pop1 = coord2.open_or_focus_popout(note1, nullptr, false);
    REQUIRE(pop1 != nullptr);
    pop1->note_pane().set_edit_mode(coord2.store(), false);

    OffscreenDib dib(960, 640);
    REQUIRE(dib.valid());
    mw.paint_to_dc(dib.dc());
    pop1->paint_to_dc(dib.dc());

    // Assert — first-paint body/editor typography is 18px and View menu checks 18px.
    REQUIRE(mw.note_pane().view_layout().blocks.size() >= 2u);
    REQUIRE(pop1->note_pane().view_layout().blocks.size() >= 2u);
    CHECK_EQ(query_dwrite_font_size_at(mw.note_pane().view_layout().blocks[1].text_layout.get(), 0u),
             18.0f);
    CHECK_EQ(
        query_dwrite_font_size_at(pop1->note_pane().view_layout().blocks[1].text_layout.get(), 0u),
        18.0f);
    CHECK_EQ(query_hfont_abs_height(mw.note_pane().editor_host().font_handle()), 18);
    CHECK_EQ(query_hfont_abs_height(pop1->note_pane().editor_host().font_handle()), 18);

    platform::UniqueHMenu view_menu = mw.build_view_menu();
    REQUIRE(static_cast<bool>(view_menu));
    CHECK_EQ(find_checked_font_preset_in_view_menu(view_menu.get()), 18);

    // Step to 20px and open a fresh second PopOutWindow: verify it boots directly at 20px.
    CHECK(coord2.step_viewer_font_size(+1));
    CHECK_EQ(coord2.viewer_font_size_dip(), 20);

    ui::PopOutWindow* pop2 = coord2.open_or_focus_popout(note2, nullptr, false);
    REQUIRE(pop2 != nullptr);
    pop2->note_pane().set_edit_mode(coord2.store(), false);
    pop2->paint_to_dc(dib.dc());

    REQUIRE(pop2->note_pane().view_layout().blocks.size() >= 2u);
    CHECK_EQ(
        query_dwrite_font_size_at(pop2->note_pane().view_layout().blocks[1].text_layout.get(), 0u),
        20.0f);
    CHECK_EQ(query_hfont_abs_height(pop2->note_pane().editor_host().font_handle()), 20);
    CHECK_EQ(::IsWindowVisible(mw.hwnd()), FALSE);
    CHECK_EQ(::IsWindowVisible(pop1->hwnd()), FALSE);
    CHECK_EQ(::IsWindowVisible(pop2->hwnd()), FALSE);

    coord2.close_all_popouts();
    mw.destroy();
}

}  // namespace pin_notes
