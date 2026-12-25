#include "TestFramework.hpp"
#include "PlatformTestHelpers.hpp"

#include "core/LayoutModel.hpp"
#include "core/NoteTypes.hpp"
#include "platform/Win32Handles.hpp"
#include "ui/FontLoader.hpp"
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

#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

namespace {

using pin_notes::core::ChaptersVisibility;
using pin_notes::core::MainWindowLayout;
using pin_notes::core::NoteFormat;
using pin_notes::core::PopOutWindowLayout;
using pin_notes::core::SizeDip;
using pin_notes::platform::UniqueComPtr;
using pin_notes::platform::UniqueGdiObject;
using pin_notes::platform::UniqueHandle;
using pin_notes::test_platform::ScopedTempDir;
using pin_notes::test_platform::create_dwrite_factory;
using pin_notes::test_platform::write_file_bytes;
using pin_notes::ui::FontLoader;
using pin_notes::ui::Theme;
using pin_notes::ui::Win98ChromeMetrics;
using pin_notes::ui::compute_win98_main_layout;
using pin_notes::ui::compute_win98_popout_layout;
using pin_notes::ui::default_win98_theme;
using pin_notes::ui::kBundledFontFilenames;
using pin_notes::ui::kDefaultStartupPolicyBlockedMessage;
using pin_notes::ui::kDefaultStartupPolicyBlockedTitle;
using pin_notes::ui::kDefaultWatcherCapWarningText;
using pin_notes::ui::kDefaultWatcherOfflineWarningText;
using pin_notes::ui::kMinBaseBodyFontDip;
using pin_notes::ui::to_d2d_color;
using pin_notes::ui::win98_chrome_metrics;

bool near_float(float a, float b, float eps = 0.002f) noexcept {
    return std::fabs(a - b) <= eps;
}

}  // namespace

TEST(Slice31_Theme, DefaultWin98PaletteOpaqueD2DColorsTypographyAndCopyConstants) {
    const Theme& theme = default_win98_theme();

    // 100% opaque eXperience11 Windows Classic palette tokens.
    CHECK_EQ(theme.palette.chrome_face, RGB(212, 208, 200));
    CHECK_EQ(theme.palette.scrollbar_track_bg, RGB(236, 234, 228));
    CHECK_EQ(theme.palette.title_active_left, RGB(10, 36, 106));
    CHECK_EQ(theme.palette.title_active_right, RGB(166, 202, 240));
    CHECK_EQ(theme.palette.title_inactive_left, RGB(128, 128, 128));
    CHECK_EQ(theme.palette.title_inactive_right, RGB(192, 192, 192));
    CHECK_EQ(theme.palette.highlight, RGB(255, 255, 255));
    CHECK_EQ(theme.palette.shadow, RGB(128, 128, 128));
    CHECK_EQ(theme.palette.dark_shadow, RGB(0, 0, 0));
    CHECK_EQ(theme.palette.frame_outer_shadow, RGB(64, 64, 64));
    CHECK_EQ(theme.palette.surface, RGB(255, 255, 255));
    CHECK_EQ(theme.palette.text_primary, RGB(0, 0, 0));
    CHECK_EQ(theme.palette.title_text, RGB(255, 255, 255));
    CHECK_EQ(theme.palette.title_inactive_text, RGB(212, 208, 200));

    // to_d2d_color always emits 100% opaque (a = 1.0f).
    const D2D1_COLOR_F chrome_d2d = to_d2d_color(theme.palette.chrome_face);
    CHECK(near_float(chrome_d2d.r, 212.0f / 255.0f));
    CHECK(near_float(chrome_d2d.g, 208.0f / 255.0f));
    CHECK(near_float(chrome_d2d.b, 200.0f / 255.0f));
    CHECK_EQ(chrome_d2d.a, 1.0f);

    const D2D1_COLOR_F black_d2d = to_d2d_color(RGB(0, 0, 0));
    CHECK_EQ(black_d2d.r, 0.0f);
    CHECK_EQ(black_d2d.g, 0.0f);
    CHECK_EQ(black_d2d.b, 0.0f);
    CHECK_EQ(black_d2d.a, 1.0f);

    const D2D1_COLOR_F link_d2d = to_d2d_color(theme.palette.hyperlink);
    CHECK_EQ(link_d2d.a, 1.0f);

    // Typography invariants (>= 12 DIP base body, 12 DIP code, H1..H6 non-increasing >= 12 DIP).
    CHECK_EQ(kMinBaseBodyFontDip, 12.0f);
    CHECK(theme.typography.base_body_dip >= kMinBaseBodyFontDip);
    CHECK_EQ(theme.typography.code_dip, 12.0f);
    for (int level = 1; level <= 6; ++level) {
        CHECK(theme.typography.heading_dip(level) >= kMinBaseBodyFontDip);
        if (level > 1) {
            CHECK(theme.typography.heading_dip(level - 1) >= theme.typography.heading_dip(level));
        }
    }

    // Tunable default copy constants for DEC-013 and DEC-014.
    CHECK(!kDefaultWatcherCapWarningText.empty());
    CHECK(!kDefaultWatcherOfflineWarningText.empty());
    CHECK(!kDefaultStartupPolicyBlockedTitle.empty());
    CHECK(!kDefaultStartupPolicyBlockedMessage.empty());
}

TEST(Slice31_Theme, Win98ChromeMetricsAndMainAndPopOutLayouts) {
    // Restored vs Maximized eXperience11 Classic chrome metrics.
    const Win98ChromeMetrics restored = win98_chrome_metrics(false);
    CHECK_EQ(restored.outer_inset_dip, 4.0f);
    CHECK_EQ(restored.title_strip_dip, 18.0f);
    CHECK_EQ(restored.title_gap_dip, 1.0f);
    CHECK_EQ(restored.button_pad_dip, 2.0f);
    CHECK_EQ(restored.caption_height_dip, 22);

    const Win98ChromeMetrics maximized = win98_chrome_metrics(true);
    CHECK_EQ(maximized.outer_inset_dip, 0.0f);
    CHECK_EQ(maximized.title_strip_dip, 18.0f);
    CHECK_EQ(maximized.title_gap_dip, 1.0f);
    CHECK_EQ(maximized.button_pad_dip, 2.0f);
    CHECK_EQ(maximized.caption_height_dip, 18);

    const SizeDip window_dip{1000.0f, 640.0f};

    // Main layout: .md Expanded (restored) -> inset 4, all 3 panels shown.
    const MainWindowLayout main_md_exp = compute_win98_main_layout(
        window_dip, NoteFormat::Markdown, ChaptersVisibility::Expanded, false);
    CHECK_EQ(main_md_exp.title_bar.x, 4.0f);
    CHECK_EQ(main_md_exp.title_bar.y, 4.0f);
    CHECK_EQ(main_md_exp.title_bar.height, 18.0f);
    CHECK(main_md_exp.show_left_panel);
    CHECK(main_md_exp.show_chapters_panel);
    CHECK(!main_md_exp.chapters_panel.empty());

    // Main layout: .md Expanded (maximized) -> inset 0, title bar at (0, 0).
    const MainWindowLayout main_md_max = compute_win98_main_layout(
        window_dip, NoteFormat::Markdown, ChaptersVisibility::Expanded, true);
    CHECK_EQ(main_md_max.title_bar.x, 0.0f);
    CHECK_EQ(main_md_max.title_bar.y, 0.0f);
    CHECK_EQ(main_md_max.title_bar.width, 1000.0f);
    CHECK(main_md_max.show_left_panel);
    CHECK(main_md_max.show_chapters_panel);

    // Main layout: .md Collapsed -> Chapters Panel omitted.
    const MainWindowLayout main_md_col = compute_win98_main_layout(
        window_dip, NoteFormat::Markdown, ChaptersVisibility::Collapsed, false);
    CHECK(main_md_col.show_left_panel);
    CHECK(!main_md_col.show_chapters_panel);
    CHECK(main_md_col.chapters_panel.empty());

    // Main layout: .txt Expanded -> Chapters Panel omitted even when Expanded requested.
    const MainWindowLayout main_txt = compute_win98_main_layout(
        window_dip, NoteFormat::PlainText, ChaptersVisibility::Expanded, false);
    CHECK(main_txt.show_left_panel);
    CHECK(!main_txt.show_chapters_panel);
    CHECK(main_txt.chapters_panel.empty());

    // Pop-Out layout: .md Expanded (restored vs maximized), .md Collapsed, .txt Expanded.
    const PopOutWindowLayout pop_md_exp = compute_win98_popout_layout(
        SizeDip{760.0f, 520.0f}, NoteFormat::Markdown, ChaptersVisibility::Expanded, false);
    CHECK_EQ(pop_md_exp.title_bar.x, 4.0f);
    CHECK_EQ(pop_md_exp.title_bar.y, 4.0f);
    CHECK_EQ(pop_md_exp.title_bar.height, 18.0f);
    CHECK(pop_md_exp.show_chapters_panel);
    CHECK(!pop_md_exp.chapters_panel.empty());

    const PopOutWindowLayout pop_md_max = compute_win98_popout_layout(
        SizeDip{760.0f, 520.0f}, NoteFormat::Markdown, ChaptersVisibility::Expanded, true);
    CHECK_EQ(pop_md_max.title_bar.x, 0.0f);
    CHECK_EQ(pop_md_max.title_bar.y, 0.0f);
    CHECK(pop_md_max.show_chapters_panel);

    const PopOutWindowLayout pop_md_col = compute_win98_popout_layout(
        SizeDip{760.0f, 520.0f}, NoteFormat::Markdown, ChaptersVisibility::Collapsed, false);
    CHECK(!pop_md_col.show_chapters_panel);
    CHECK(pop_md_col.chapters_panel.empty());

    const PopOutWindowLayout pop_txt = compute_win98_popout_layout(
        SizeDip{760.0f, 520.0f}, NoteFormat::PlainText, ChaptersVisibility::Expanded, false);
    CHECK(!pop_txt.show_chapters_panel);
    CHECK(pop_txt.chapters_panel.empty());
}

TEST(Slice31_FontLoader, LoadsBundledIbmPlexStaticFontsInDirectWriteAndGdiAndUnloadsCleanly) {
    UniqueComPtr<IDWriteFactory> factory = create_dwrite_factory();
    REQUIRE(static_cast<bool>(factory));

    FontLoader loader{};
    CHECK(!loader.using_bundled_fonts());
    CHECK_EQ(loader.loaded_font_count(), std::size_t{0});
    CHECK(loader.dwrite_collection() == nullptr);
    CHECK(loader.base_body_font_dip() >= 12.0f);

    REQUIRE(loader.load_default(factory.get()));
    CHECK(loader.using_bundled_fonts());
    CHECK_EQ(loader.loaded_font_count(), std::size_t{5});
    CHECK(loader.sans_family_name() == L"IBM Plex Sans");
    CHECK(loader.mono_family_name() == L"IBM Plex Mono");
    CHECK(loader.base_body_font_dip() >= 12.0f);

    IDWriteFontCollection* collection = loader.dwrite_collection();
    REQUIRE(collection != nullptr);

    UINT32 sans_idx = 0;
    BOOL sans_exists = FALSE;
    CHECK(SUCCEEDED(collection->FindFamilyName(L"IBM Plex Sans", &sans_idx, &sans_exists)));
    CHECK(sans_exists != FALSE);

    UINT32 mono_idx = 0;
    BOOL mono_exists = FALSE;
    CHECK(SUCCEEDED(collection->FindFamilyName(L"IBM Plex Mono", &mono_idx, &mono_exists)));
    CHECK(mono_exists != FALSE);

    // Verify DirectWrite resolves all 5 real faces with zero faux bold/oblique synthesis.
    {
        UniqueComPtr<IDWriteFontFamily> sans_family{};
        REQUIRE(SUCCEEDED(collection->GetFontFamily(sans_idx, sans_family.put())));
        REQUIRE(static_cast<bool>(sans_family));

        struct ExpectedFace {
            DWRITE_FONT_WEIGHT weight;
            DWRITE_FONT_STYLE style;
        };
        constexpr std::array<ExpectedFace, 4> kSansFaces = {{
            {DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_FONT_STYLE_NORMAL},
            {DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_FONT_STYLE_ITALIC},
            {DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL},
            {DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_ITALIC},
        }};
        for (const ExpectedFace& face : kSansFaces) {
            UniqueComPtr<IDWriteFont> font{};
            REQUIRE(SUCCEEDED(sans_family->GetFirstMatchingFont(
                face.weight, DWRITE_FONT_STRETCH_NORMAL, face.style, font.put())));
            REQUIRE(static_cast<bool>(font));
            CHECK_EQ(font->GetSimulations(), DWRITE_FONT_SIMULATIONS_NONE);
            CHECK_EQ(font->GetWeight(), face.weight);
            CHECK_EQ(font->GetStyle(), face.style);
        }

        UniqueComPtr<IDWriteFontFamily> mono_family{};
        REQUIRE(SUCCEEDED(collection->GetFontFamily(mono_idx, mono_family.put())));
        REQUIRE(static_cast<bool>(mono_family));
        UniqueComPtr<IDWriteFont> mono_font{};
        REQUIRE(SUCCEEDED(mono_family->GetFirstMatchingFont(
            DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_FONT_STRETCH_NORMAL, DWRITE_FONT_STYLE_NORMAL,
            mono_font.put())));
        REQUIRE(static_cast<bool>(mono_font));
        CHECK_EQ(mono_font->GetSimulations(), DWRITE_FONT_SIMULATIONS_NONE);
        CHECK_EQ(mono_font->GetWeight(), DWRITE_FONT_WEIGHT_MEDIUM);
        CHECK_EQ(mono_font->GetStyle(), DWRITE_FONT_STYLE_NORMAL);
    }

    // DirectWrite TextFormat creation for Medium (500), Bold (700), Italic, BoldItalic, Mono >= 16 DIP.
    auto fmt_body = loader.create_text_format(
        factory.get(), false, 16.0f, DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_FONT_STYLE_NORMAL);
    REQUIRE(static_cast<bool>(fmt_body));
    CHECK(fmt_body->GetFontSize() >= 16.0f);
    CHECK_EQ(fmt_body->GetFontWeight(), DWRITE_FONT_WEIGHT_MEDIUM);
    CHECK_EQ(fmt_body->GetFontStyle(), DWRITE_FONT_STYLE_NORMAL);

    auto fmt_bold = loader.create_text_format(
        factory.get(), false, 20.0f, DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_NORMAL);
    REQUIRE(static_cast<bool>(fmt_bold));
    CHECK_EQ(fmt_bold->GetFontWeight(), DWRITE_FONT_WEIGHT_BOLD);

    auto fmt_italic = loader.create_text_format(
        factory.get(), false, 16.0f, DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_FONT_STYLE_ITALIC);
    REQUIRE(static_cast<bool>(fmt_italic));
    CHECK_EQ(fmt_italic->GetFontStyle(), DWRITE_FONT_STYLE_ITALIC);

    auto fmt_bold_italic = loader.create_text_format(
        factory.get(), false, 18.0f, DWRITE_FONT_WEIGHT_BOLD, DWRITE_FONT_STYLE_ITALIC);
    REQUIRE(static_cast<bool>(fmt_bold_italic));
    CHECK_EQ(fmt_bold_italic->GetFontWeight(), DWRITE_FONT_WEIGHT_BOLD);
    CHECK_EQ(fmt_bold_italic->GetFontStyle(), DWRITE_FONT_STYLE_ITALIC);

    auto fmt_mono = loader.create_text_format(
        factory.get(), true, 16.0f, DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_FONT_STYLE_NORMAL);
    REQUIRE(static_cast<bool>(fmt_mono));
    CHECK(fmt_mono->GetFontSize() >= 16.0f);

    // GDI HFONT creation for Sans and Mono.
    UniqueGdiObject<HFONT> gdi_sans = loader.create_gdi_font(false, 16.0f, 1.0f, FW_MEDIUM, false);
    REQUIRE(static_cast<bool>(gdi_sans));
    CHECK_EQ(::GetObjectType(gdi_sans.get()), static_cast<DWORD>(OBJ_FONT));

    UniqueGdiObject<HFONT> gdi_mono = loader.create_gdi_font(true, 16.0f, 1.25f, FW_MEDIUM, false);
    REQUIRE(static_cast<bool>(gdi_mono));
    CHECK_EQ(::GetObjectType(gdi_mono.get()), static_cast<DWORD>(OBJ_FONT));

    // Move transfer + RAII unload leaves moved-from empty and moved-to owning.
    FontLoader moved{std::move(loader)};
    CHECK(!loader.using_bundled_fonts());
    CHECK_EQ(loader.loaded_font_count(), std::size_t{0});
    CHECK(loader.dwrite_collection() == nullptr);
    CHECK(moved.using_bundled_fonts());
    CHECK_EQ(moved.loaded_font_count(), std::size_t{5});
    CHECK(moved.dwrite_collection() != nullptr);

    moved.unload();
    CHECK(!moved.using_bundled_fonts());
    CHECK_EQ(moved.loaded_font_count(), std::size_t{0});
    CHECK(moved.dwrite_collection() == nullptr);
    CHECK(moved.sans_family_name() == L"Segoe UI");
    CHECK(moved.mono_family_name() == L"Consolas");
}

TEST(Slice31_FontLoader, MissingAndCorruptDirsFallBackToSystemFontsWithoutCrashing) {
    UniqueComPtr<IDWriteFactory> factory = create_dwrite_factory();
    REQUIRE(static_cast<bool>(factory));

    ScopedTempDir tmp(L"CorruptFonts");
    REQUIRE(!tmp.path().empty());

    // 1. Missing directory falls back cleanly to system fonts.
    {
        FontLoader loader{};
        CHECK(!loader.load_from_dir(factory.get(), tmp.path() + L"\\missing_subdir"));
        CHECK(!loader.using_bundled_fonts());
        CHECK_EQ(loader.loaded_font_count(), std::size_t{0});
        CHECK(loader.dwrite_collection() == nullptr);
        CHECK(loader.sans_family_name() == L"Segoe UI");
        CHECK(loader.mono_family_name() == L"Consolas");

        auto fmt_sans = loader.create_text_format(factory.get(), false, 16.0f);
        auto fmt_mono = loader.create_text_format(factory.get(), true, 16.0f);
        CHECK(static_cast<bool>(fmt_sans));
        CHECK(static_cast<bool>(fmt_mono));

        UniqueGdiObject<HFONT> gdi_font = loader.create_gdi_font(false, 16.0f, 1.0f);
        CHECK(static_cast<bool>(gdi_font));
    }

    // 2. Corrupt .ttf files fall back cleanly without crashing or leaking FR_PRIVATE registrations.
    for (const std::wstring_view fname : kBundledFontFilenames) {
        const std::wstring full = tmp.path() + L"\\" + std::wstring(fname);
        REQUIRE(write_file_bytes(full, "NOT_A_VALID_TTF_FILE_PAYLOAD_0123456789"));
    }
    {
        FontLoader loader{};
        CHECK(!loader.load_from_dir(factory.get(), tmp.path()));
        CHECK(!loader.using_bundled_fonts());
        CHECK_EQ(loader.loaded_font_count(), std::size_t{0});
        CHECK(loader.dwrite_collection() == nullptr);
        CHECK(loader.sans_family_name() == L"Segoe UI");
        CHECK(loader.mono_family_name() == L"Consolas");

        auto fmt_sans = loader.create_text_format(factory.get(), false, 16.0f);
        auto fmt_mono = loader.create_text_format(factory.get(), true, 16.0f);
        CHECK(static_cast<bool>(fmt_sans));
        CHECK(static_cast<bool>(fmt_mono));
    }
}
