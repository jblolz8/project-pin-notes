#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dwrite.h>

#include "TestFramework.hpp"
#include "PlatformTestHelpers.hpp"
#include "platform/StartupRegistry.hpp"
#include "platform/Win32Handles.hpp"
#include "ui/FontLoader.hpp"
#include "ui/Theme.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cwchar>
#include <limits>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

namespace platform = pin_notes::platform;
namespace ui = pin_notes::ui;
using pin_notes::test_platform::ScopedTempDir;
using pin_notes::test_platform::create_dwrite_factory;
using pin_notes::test_platform::write_file_bytes;

template <typename T>
void self_move_assign(T& dst, T& src) noexcept {
    dst = std::move(src);
}

std::wstring normalize_dir_slashes(std::wstring_view path) {
    std::wstring norm(path);
    for (wchar_t& ch : norm) {
        if (ch == L'/') {
            ch = L'\\';
        }
    }
    while (norm.size() > 1 && norm.back() == L'\\') {
        norm.pop_back();
    }
    return norm;
}

std::wstring parent_directory_of(std::wstring_view path) {
    if (path.empty()) {
        return {};
    }
    const std::wstring norm = normalize_dir_slashes(path);
    const std::size_t sep = norm.find_last_of(L'\\');
    if (sep == std::wstring::npos || sep == 0) {
        return {};
    }
    return norm.substr(0, sep);
}

bool is_existing_directory(const std::wstring& path) noexcept {
    if (path.empty()) {
        return false;
    }
    const DWORD attrs = ::GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

std::wstring join_path(std::wstring_view dir, std::wstring_view leaf) {
    std::wstring out;
    out.reserve(dir.size() + 1 + leaf.size());
    out.append(dir);
    if (!out.empty() && out.back() != L'\\') {
        out.push_back(L'\\');
    }
    out.append(leaf);
    return out;
}

std::wstring resolve_bundled_fonts_dir() {
    const std::wstring exe_path = platform::get_current_exe_path();
    const std::wstring exe_dir = parent_directory_of(exe_path);
    if (exe_dir.empty()) {
        return {};
    }

    const std::wstring primary_dir = exe_dir + L"\\assets\\fonts";
    if (is_existing_directory(primary_dir)) {
        return primary_dir;
    }

    const std::wstring parent_dir = parent_directory_of(exe_dir);
    if (!parent_dir.empty()) {
        const std::wstring dev_fallback_dir = parent_dir + L"\\assets\\fonts";
        if (is_existing_directory(dev_fallback_dir)) {
            return dev_fallback_dir;
        }
    }
    return {};
}

std::wstring get_format_family_name(IDWriteTextFormat* fmt) {
    if (fmt == nullptr) {
        return {};
    }
    const UINT32 len = fmt->GetFontFamilyNameLength();
    std::wstring buf(static_cast<std::size_t>(len) + 1, L'\0');
    if (FAILED(fmt->GetFontFamilyName(buf.data(), static_cast<UINT32>(buf.size())))) {
        return {};
    }
    buf.resize(std::wcslen(buf.c_str()));
    return buf;
}

std::wstring get_format_locale_name(IDWriteTextFormat* fmt) {
    if (fmt == nullptr) {
        return {};
    }
    const UINT32 len = fmt->GetLocaleNameLength();
    std::wstring buf(static_cast<std::size_t>(len) + 1, L'\0');
    if (FAILED(fmt->GetLocaleName(buf.data(), static_cast<UINT32>(buf.size())))) {
        return {};
    }
    buf.resize(std::wcslen(buf.c_str()));
    return buf;
}

platform::UniqueComPtr<IDWriteFontCollection> get_format_collection(IDWriteTextFormat* fmt) {
    platform::UniqueComPtr<IDWriteFontCollection> col{};
    if (fmt == nullptr) {
        return col;
    }
    if (FAILED(fmt->GetFontCollection(col.put()))) {
        col.reset();
    }
    return col;
}

int CALLBACK enum_font_family_proc(const LOGFONTW*, const TEXTMETRICW*, DWORD, LPARAM lparam) {
    *reinterpret_cast<bool*>(lparam) = true;
    return 0;
}

bool has_gdi_family(HDC dc, const wchar_t* family) noexcept {
    if (dc == nullptr || family == nullptr || family[0] == L'\0') {
        return false;
    }
    LOGFONTW lf{};
    lf.lfCharSet = DEFAULT_CHARSET;
    const std::size_t copy_len = std::min<std::size_t>(std::wcslen(family), LF_FACESIZE - 1);
    std::wmemcpy(lf.lfFaceName, family, copy_len);
    lf.lfFaceName[copy_len] = L'\0';
    bool found = false;
    ::EnumFontFamiliesExW(dc, &lf, &enum_font_family_proc, reinterpret_cast<LPARAM>(&found), 0);
    return found;
}

struct ScopedCurrentDirectory {
    ScopedCurrentDirectory() {
        const DWORD needed = ::GetCurrentDirectoryW(0, nullptr);
        if (needed > 0) {
            original_.resize(static_cast<std::size_t>(needed), L'\0');
            const DWORD written = ::GetCurrentDirectoryW(needed, original_.data());
            if (written > 0 && written < needed) {
                original_.resize(static_cast<std::size_t>(written));
            } else {
                original_.clear();
            }
        }
    }

    ~ScopedCurrentDirectory() noexcept {
        if (!original_.empty()) {
            ::SetCurrentDirectoryW(original_.c_str());
        }
    }

    ScopedCurrentDirectory(const ScopedCurrentDirectory&) = delete;
    ScopedCurrentDirectory& operator=(const ScopedCurrentDirectory&) = delete;

    bool ok() const noexcept { return !original_.empty(); }
    const std::wstring& original() const noexcept { return original_; }

private:
    std::wstring original_;
};

struct FormatGdiSample {
    float font_size = 0.0f;
    DWRITE_FONT_WEIGHT font_weight = DWRITE_FONT_WEIGHT_NORMAL;
    DWRITE_FONT_STYLE font_style = DWRITE_FONT_STYLE_NORMAL;
    LONG gdi_height = 0;

    bool operator==(const FormatGdiSample& other) const noexcept {
        return font_size == other.font_size && font_weight == other.font_weight &&
               font_style == other.font_style && gdi_height == other.gdi_height;
    }
};

constexpr std::string_view kTruncatedSfntHeader(
    "\x00\x01\x00\x00\x00\x01\x00\x00\x00\x00\x00\x00", 12);

}  // namespace

TEST(Slice31_FontLoader, NumericFloorClampsCollectionBindingLocaleSanitizationAndGdiLogFont) {
    // Arrange
    auto factory = create_dwrite_factory();
    REQUIRE(static_cast<bool>(factory));

    platform::UniqueComPtr<IDWriteFontCollection> sys_col{};
    REQUIRE(SUCCEEDED(factory->GetSystemFontCollection(sys_col.put())));
    REQUIRE(static_cast<bool>(sys_col));

    ui::FontLoader loader{};
    REQUIRE(loader.load_default(factory.get()));
    REQUIRE(loader.dwrite_collection() != nullptr);

    // Act & Assert: base body font DIP floor clamping
    constexpr std::array<float, 8> kClampedBaseSizes = {
        0.0f,
        -0.0f,
        -16.0f,
        12.0f,
        15.999f,
        std::numeric_limits<float>::quiet_NaN(),
        std::numeric_limits<float>::infinity(),
        -std::numeric_limits<float>::infinity(),
    };
    for (const float candidate : kClampedBaseSizes) {
        loader.set_base_body_font_dip(candidate);
        CHECK_EQ(loader.base_body_font_dip(), ui::kMinBaseBodyFontDip);
    }

    loader.set_base_body_font_dip(20.0f);
    CHECK_EQ(loader.base_body_font_dip(), 20.0f);

    // Null factory yields empty format
    CHECK(!static_cast<bool>(loader.create_text_format(nullptr, false, 16.0f)));

    // Invalid sizes & locales fall back cleanly while preserving private collection binding
    constexpr std::array<float, 4> kBadSizes = {
        0.0f,
        -4.0f,
        std::numeric_limits<float>::quiet_NaN(),
        std::numeric_limits<float>::infinity(),
    };
    const std::array<std::wstring_view, 2> kBadLocales = {
        std::wstring_view{},
        std::wstring_view(L"en\0xx", 5),
    };
    for (const float bad_size : kBadSizes) {
        for (const std::wstring_view bad_locale : kBadLocales) {
            auto fmt = loader.create_text_format(factory.get(), false, bad_size,
                                                 DWRITE_FONT_WEIGHT_MEDIUM,
                                                 DWRITE_FONT_STYLE_NORMAL, bad_locale);
            REQUIRE(static_cast<bool>(fmt));
            CHECK_EQ(fmt->GetFontSize(), 20.0f);
            CHECK(get_format_collection(fmt.get()).get() == loader.dwrite_collection());
            CHECK(get_format_family_name(fmt.get()) == L"IBM Plex Sans");
            CHECK(get_format_locale_name(fmt.get()) == L"en-us");
        }
    }

    auto mono_fmt = loader.create_text_format(factory.get(), true, -1.0f);
    REQUIRE(static_cast<bool>(mono_fmt));
    CHECK_EQ(mono_fmt->GetFontSize(), 20.0f);
    CHECK(get_format_collection(mono_fmt.get()).get() == loader.dwrite_collection());
    CHECK(get_format_family_name(mono_fmt.get()) == L"IBM Plex Mono");

    // Invalid DPI scales sanitize to 1.0f with base body size (20 DIP -> -20 px height)
    constexpr std::array<float, 4> kBadScales = {
        0.0f,
        -2.0f,
        std::numeric_limits<float>::quiet_NaN(),
        std::numeric_limits<float>::infinity(),
    };
    for (const float bad_scale : kBadScales) {
        auto hfont = loader.create_gdi_font(false, 0.0f, bad_scale);
        REQUIRE(static_cast<bool>(hfont));
        LOGFONTW lf{};
        REQUIRE(::GetObjectW(hfont.get(), sizeof(LOGFONTW), &lf) ==
                static_cast<int>(sizeof(LOGFONTW)));
        CHECK_EQ(lf.lfHeight, static_cast<LONG>(-20));
    }

    // GDI face resolution confirms FR_PRIVATE bundled Medium & Bold fonts are selected by Win32 Name ID 1
    platform::UniqueMemoryDc dc(::CreateCompatibleDC(nullptr));
    REQUIRE(static_cast<bool>(dc));
    auto sans_gdi = loader.create_gdi_font(false, 16.0f, 1.0f);
    REQUIRE(static_cast<bool>(sans_gdi));
    HGDIOBJ old_font = ::SelectObject(dc.get(), sans_gdi.get());
    REQUIRE(old_font != nullptr && old_font != HGDI_ERROR);
    wchar_t face[LF_FACESIZE] = {};
    const int face_len = ::GetTextFaceW(dc.get(), LF_FACESIZE, face);
    TEXTMETRICW tm_med{};
    const BOOL got_tm_med = ::GetTextMetricsW(dc.get(), &tm_med);
    ::SelectObject(dc.get(), old_font);
    CHECK(face_len > 0 && face_len <= LF_FACESIZE);
    CHECK(std::wstring_view(face) == L"IBM Plex Sans Medium");
    CHECK(got_tm_med != FALSE);
    CHECK_EQ(tm_med.tmWeight, static_cast<LONG>(FW_MEDIUM));

    auto sans_bold_gdi = loader.create_gdi_font(false, 16.0f, 1.0f, FW_BOLD, false);
    REQUIRE(static_cast<bool>(sans_bold_gdi));
    old_font = ::SelectObject(dc.get(), sans_bold_gdi.get());
    REQUIRE(old_font != nullptr && old_font != HGDI_ERROR);
    wchar_t bold_face[LF_FACESIZE] = {};
    const int bold_face_len = ::GetTextFaceW(dc.get(), LF_FACESIZE, bold_face);
    TEXTMETRICW tm_bold{};
    const BOOL got_tm_bold = ::GetTextMetricsW(dc.get(), &tm_bold);
    ::SelectObject(dc.get(), old_font);
    CHECK(bold_face_len > 0 && bold_face_len <= LF_FACESIZE);
    CHECK(std::wstring_view(bold_face) == L"IBM Plex Sans");
    CHECK(got_tm_bold != FALSE);
    CHECK_EQ(tm_bold.tmWeight, static_cast<LONG>(FW_BOLD));

    // Double unload is a safe no-op and post-unload formats bind the system collection
    loader.unload();
    loader.unload();
    CHECK_EQ(loader.loaded_font_count(), static_cast<std::size_t>(0));
    CHECK(!loader.using_bundled_fonts());
    CHECK(loader.dwrite_collection() == nullptr);

    auto fallback_sans = loader.create_text_format(factory.get(), false, 16.0f);
    REQUIRE(static_cast<bool>(fallback_sans));
    CHECK(get_format_collection(fallback_sans.get()).get() == sys_col.get());
    CHECK(get_format_family_name(fallback_sans.get()) == L"Segoe UI");

    auto fallback_mono = loader.create_text_format(factory.get(), true, 16.0f);
    REQUIRE(static_cast<bool>(fallback_mono));
    CHECK(get_format_collection(fallback_mono.get()).get() == sys_col.get());
    CHECK(get_format_family_name(fallback_mono.get()) == L"Consolas");
}

TEST(Slice31_FontLoader, PathNormalizationZeroByteTruncatedSfntAndPartialMonoBundle) {
    // Arrange
    const std::wstring fonts_dir = resolve_bundled_fonts_dir();
    REQUIRE(!fonts_dir.empty());

    auto factory = create_dwrite_factory();
    REQUIRE(static_cast<bool>(factory));

    platform::UniqueComPtr<IDWriteFontCollection> sys_col{};
    REQUIRE(SUCCEEDED(factory->GetSystemFontCollection(sys_col.put())));
    REQUIRE(static_cast<bool>(sys_col));

    // (a) Empty and embedded-NUL paths are rejected cleanly
    {
        ui::FontLoader loader{};
        CHECK(!loader.load_from_dir(factory.get(), L""));
        CHECK_EQ(loader.loaded_font_count(), static_cast<std::size_t>(0));
        CHECK(!loader.using_bundled_fonts());
        CHECK(loader.dwrite_collection() == nullptr);
        CHECK(loader.sans_family_name() == L"Segoe UI");
        CHECK(loader.mono_family_name() == L"Consolas");

        const std::wstring nul_path = fonts_dir + std::wstring(L"\0bad", 4);
        CHECK(!loader.load_from_dir(factory.get(), nul_path));
        CHECK_EQ(loader.loaded_font_count(), static_cast<std::size_t>(0));
        CHECK(!loader.using_bundled_fonts());
        CHECK(loader.dwrite_collection() == nullptr);
        CHECK(loader.sans_family_name() == L"Segoe UI");
        CHECK(loader.mono_family_name() == L"Consolas");
    }

    // (b) Forward slashes and repeated trailing slashes normalize cleanly
    {
        std::wstring slash_dir = fonts_dir;
        for (wchar_t& ch : slash_dir) {
            if (ch == L'\\') {
                ch = L'/';
            }
        }
        slash_dir += L"///";

        ui::FontLoader loader{};
        CHECK(loader.load_from_dir(factory.get(), slash_dir));
        CHECK_EQ(loader.loaded_font_count(), static_cast<std::size_t>(5));
        CHECK(loader.using_bundled_fonts());
        CHECK(loader.dwrite_collection() != nullptr);
    }

    // (c) Zero-byte files and 12-byte truncated sfnt headers fail cleanly
    {
        ScopedTempDir tmp_corrupt(L"Corrupt");
        REQUIRE(tmp_corrupt.ok());
        ui::FontLoader loader{};

        for (const std::wstring_view filename : ui::kBundledFontFilenames) {
            REQUIRE(write_file_bytes(join_path(tmp_corrupt.path(), filename), std::string_view{}));
        }
        CHECK(!loader.load_from_dir(factory.get(), tmp_corrupt.path()));
        CHECK_EQ(loader.loaded_font_count(), static_cast<std::size_t>(0));
        CHECK(loader.dwrite_collection() == nullptr);

        for (const std::wstring_view filename : ui::kBundledFontFilenames) {
            REQUIRE(write_file_bytes(join_path(tmp_corrupt.path(), filename), kTruncatedSfntHeader));
        }
        CHECK(!loader.load_from_dir(factory.get(), tmp_corrupt.path()));
        CHECK_EQ(loader.loaded_font_count(), static_cast<std::size_t>(0));
        CHECK(loader.dwrite_collection() == nullptr);
    }

    // (d) Partial bundle with valid mono only falls back sans to system collection
    {
        ScopedTempDir tmp_partial(L"Partial");
        REQUIRE(tmp_partial.ok());

        const std::wstring src_mono = join_path(fonts_dir, L"IBMPlexMono-Medium.ttf");
        const std::wstring dst_mono = join_path(tmp_partial.path(), L"IBMPlexMono-Medium.ttf");
        REQUIRE(::CopyFileW(src_mono.c_str(), dst_mono.c_str(), FALSE) != FALSE);
        REQUIRE(write_file_bytes(join_path(tmp_partial.path(), L"IBMPlexSans-Medium.ttf"),
                                 std::string_view{}));
        REQUIRE(write_file_bytes(join_path(tmp_partial.path(), L"IBMPlexSans-Bold.ttf"),
                                 kTruncatedSfntHeader));

        ui::FontLoader partial{};
        REQUIRE(partial.load_from_dir(factory.get(), tmp_partial.path()));
        CHECK(partial.using_bundled_fonts());
        CHECK_EQ(partial.loaded_font_count(), static_cast<std::size_t>(1));
        CHECK(partial.mono_family_name() == L"IBM Plex Mono");
        CHECK(partial.sans_family_name() == L"Segoe UI");

        auto mono_fmt = partial.create_text_format(factory.get(), true, 16.0f);
        REQUIRE(static_cast<bool>(mono_fmt));
        CHECK(get_format_collection(mono_fmt.get()).get() == partial.dwrite_collection());
        CHECK(get_format_family_name(mono_fmt.get()) == L"IBM Plex Mono");

        auto sans_fmt = partial.create_text_format(factory.get(), false, 16.0f);
        REQUIRE(static_cast<bool>(sans_fmt));
        CHECK(get_format_collection(sans_fmt.get()).get() == sys_col.get());
        CHECK(get_format_family_name(sans_fmt.get()) == L"Segoe UI");
    }
}

TEST(Slice31_FontLoader, OccupiedMoveAssignTransitionChainAndGdiRoundTripZeroLeak) {
    // Arrange
    const std::wstring fonts_dir = resolve_bundled_fonts_dir();
    REQUIRE(!fonts_dir.empty());

    auto factory = create_dwrite_factory();
    REQUIRE(static_cast<bool>(factory));

    platform::UniqueMemoryDc dc(::CreateCompatibleDC(nullptr));
    REQUIRE(static_cast<bool>(dc));

    const bool sans_before = has_gdi_family(dc.get(), L"IBM Plex Sans");
    // Static IBMPlexMono-Medium.ttf uses Win32 GDI family name (Name ID 1) "IBM Plex Mono Medium".
    const bool mono_before = has_gdi_family(dc.get(), L"IBM Plex Mono Medium");

    // Declare ScopedTempDir instances BEFORE FontLoader instances so unload precedes directory deletion
    ScopedTempDir tmp_mono(L"MonoStep");
    REQUIRE(tmp_mono.ok());
    ScopedTempDir tmp_bad(L"BadStep");
    REQUIRE(tmp_bad.ok());

    const std::wstring src_mono = join_path(fonts_dir, L"IBMPlexMono-Medium.ttf");
    REQUIRE(::CopyFileW(src_mono.c_str(),
                        join_path(tmp_mono.path(), L"IBMPlexMono-Medium.ttf").c_str(),
                        FALSE) != FALSE);
    REQUIRE(write_file_bytes(join_path(tmp_bad.path(), L"IBMPlexMono-Medium.ttf"), "INVALID_TTF"));

    ui::FontLoader a{};
    ui::FontLoader b{};
    REQUIRE(a.load_default(factory.get()));
    a.set_base_body_font_dip(20.0f);
    REQUIRE(b.load_from_dir(factory.get(), fonts_dir));

    // Act: occupied move assignment followed by self-move assignment
    a = std::move(b);
    self_move_assign(a, a);

    // Assert post-move ownership and GDI visibility
    CHECK_EQ(b.loaded_font_count(), static_cast<std::size_t>(0));
    CHECK(!b.using_bundled_fonts());
    CHECK(b.dwrite_collection() == nullptr);

    CHECK_EQ(a.loaded_font_count(), static_cast<std::size_t>(5));
    CHECK(a.dwrite_collection() != nullptr);
    CHECK_EQ(a.base_body_font_dip(), 16.0f);
    CHECK(has_gdi_family(dc.get(), L"IBM Plex Sans"));

    // Transition to mono-only bundle while preserving base body DIP
    a.set_base_body_font_dip(22.0f);
    REQUIRE(a.load_from_dir(factory.get(), tmp_mono.path()));
    CHECK_EQ(a.loaded_font_count(), static_cast<std::size_t>(1));
    CHECK(a.sans_family_name() == L"Segoe UI");
    CHECK(a.mono_family_name() == L"IBM Plex Mono");
    CHECK_EQ(a.base_body_font_dip(), 22.0f);
    CHECK_EQ(has_gdi_family(dc.get(), L"IBM Plex Sans"), sans_before);
    CHECK(has_gdi_family(dc.get(), L"IBM Plex Mono Medium"));

    // Transition to corrupt bundle rolls back registrations while preserving base body DIP
    CHECK(!a.load_from_dir(factory.get(), tmp_bad.path()));
    CHECK_EQ(a.loaded_font_count(), static_cast<std::size_t>(0));
    CHECK(a.dwrite_collection() == nullptr);
    CHECK(a.sans_family_name() == L"Segoe UI");
    CHECK(a.mono_family_name() == L"Consolas");
    CHECK_EQ(a.base_body_font_dip(), 22.0f);
    CHECK_EQ(has_gdi_family(dc.get(), L"IBM Plex Mono Medium"), mono_before);

    // Reload default bundle and verify unload restores baseline GDI visibility
    REQUIRE(a.load_default(factory.get()));
    CHECK_EQ(a.loaded_font_count(), static_cast<std::size_t>(5));
    CHECK_EQ(a.base_body_font_dip(), 22.0f);

    a.unload();
    CHECK_EQ(has_gdi_family(dc.get(), L"IBM Plex Sans"), sans_before);
    CHECK_EQ(has_gdi_family(dc.get(), L"IBM Plex Mono Medium"), mono_before);
}

TEST(Slice31_FontLoader, LoadUnloadChurnAndMultiDpiSoakZeroPrivateFontOrGdiLeak) {
    // Arrange
    const std::wstring fonts_dir = resolve_bundled_fonts_dir();
    REQUIRE(!fonts_dir.empty());

    std::array<std::wstring, ui::kBundledFontFilenames.size()> font_paths{};
    for (std::size_t i = 0; i < ui::kBundledFontFilenames.size(); ++i) {
        font_paths[i] = join_path(fonts_dir, ui::kBundledFontFilenames[i]);
    }

    auto factory = create_dwrite_factory();
    REQUIRE(static_cast<bool>(factory));

    // Warm up one load/unload + format + HFONT cycle so one-time OS/GDI caches settle
    {
        ui::FontLoader warmup{};
        REQUIRE(warmup.load_default(factory.get()));
        auto fmt = warmup.create_text_format(factory.get(), false, 16.0f);
        REQUIRE(static_cast<bool>(fmt));
        auto hfont = warmup.create_gdi_font(false, 16.0f, 1.0f);
        REQUIRE(static_cast<bool>(hfont));
        warmup.unload();
    }

    const HANDLE proc = ::GetCurrentProcess();
    const DWORD base_gdi = ::GetGuiResources(proc, GR_GDIOBJECTS);
    const DWORD base_user = ::GetGuiResources(proc, GR_USEROBJECTS);

    // Act 1: 8 cycles of occupied move-assign churn verifying zero leaked FR_PRIVATE refs
    for (int cycle = 0; cycle < 8; ++cycle) {
        ui::FontLoader loader_a{};
        ui::FontLoader loader_b{};
        REQUIRE(loader_a.load_default(factory.get()));
        REQUIRE(loader_b.load_default(factory.get()));
        loader_a = std::move(loader_b);
        self_move_assign(loader_a, loader_a);
        loader_a.unload();

        CHECK_EQ(loader_a.loaded_font_count(), static_cast<std::size_t>(0));
        CHECK(loader_a.dwrite_collection() == nullptr);
        for (const std::wstring& path : font_paths) {
            const BOOL removed = ::RemoveFontResourceExW(path.c_str(), FR_PRIVATE, nullptr);
            CHECK(removed == FALSE);
            if (removed != FALSE) {
                for (int drain = 0; drain < 32; ++drain) {
                    if (::RemoveFontResourceExW(path.c_str(), FR_PRIVATE, nullptr) == FALSE) {
                        break;
                    }
                }
            }
        }
    }

    // Act 2: Deterministic 200-iteration multi-DPI soak across two identical seeded passes
    constexpr std::array<float, 6> kSizes = {28.0f, 24.0f, 20.0f, 18.0f, 17.0f, 16.0f};
    constexpr std::array<float, 8> kScales = {1.0f, 1.25f, 1.5f, 1.75f, 2.0f, 2.25f, 2.5f, 3.0f};
    constexpr std::size_t kIterations = 200;
    constexpr std::uint32_t kSeed = 0xF07731u;

    {
        ui::FontLoader loader{};
        REQUIRE(loader.load_default(factory.get()));

        auto run_pass = [&]() -> std::vector<FormatGdiSample> {
            std::mt19937 rng{kSeed};
            std::uniform_int_distribution<std::size_t> size_dist(0, kSizes.size() - 1);
            std::uniform_int_distribution<std::size_t> scale_dist(0, kScales.size() - 1);
            std::uniform_int_distribution<int> bool_dist(0, 1);

            std::vector<FormatGdiSample> samples;
            samples.reserve(kIterations);

            for (std::size_t i = 0; i < kIterations; ++i) {
                const float size_dip = kSizes[size_dist(rng)];
                const float dpi_scale = kScales[scale_dist(rng)];
                const bool monospace = bool_dist(rng) != 0;
                const bool bold = bool_dist(rng) != 0;
                const bool italic = bool_dist(rng) != 0;

                const DWRITE_FONT_WEIGHT dw_weight =
                    bold ? DWRITE_FONT_WEIGHT_BOLD : DWRITE_FONT_WEIGHT_MEDIUM;
                const int gdi_weight = bold ? FW_BOLD : FW_MEDIUM;
                const DWRITE_FONT_STYLE dw_style =
                    italic ? DWRITE_FONT_STYLE_ITALIC : DWRITE_FONT_STYLE_NORMAL;

                auto fmt = loader.create_text_format(factory.get(), monospace, size_dip, dw_weight,
                                                     dw_style);
                CHECK(static_cast<bool>(fmt));
                if (!fmt) {
                    samples.clear();
                    return samples;
                }
                CHECK_EQ(fmt->GetFontSize(), size_dip);
                CHECK_EQ(fmt->GetFontWeight(), dw_weight);
                CHECK_EQ(fmt->GetFontStyle(), dw_style);

                auto hfont =
                    loader.create_gdi_font(monospace, size_dip, dpi_scale, gdi_weight, italic);
                CHECK(static_cast<bool>(hfont));
                if (!hfont) {
                    samples.clear();
                    return samples;
                }
                LOGFONTW lf{};
                const int obj_bytes = ::GetObjectW(hfont.get(), sizeof(LOGFONTW), &lf);
                CHECK_EQ(obj_bytes, static_cast<int>(sizeof(LOGFONTW)));
                const LONG expected_height =
                    static_cast<LONG>(-std::max(1, ui::dip_to_px(size_dip, dpi_scale)));
                CHECK_EQ(lf.lfHeight, expected_height);

                samples.push_back(FormatGdiSample{
                    fmt->GetFontSize(),
                    fmt->GetFontWeight(),
                    fmt->GetFontStyle(),
                    lf.lfHeight,
                });
            }
            return samples;
        };

        const std::vector<FormatGdiSample> pass1 = run_pass();
        const std::vector<FormatGdiSample> pass2 = run_pass();
        REQUIRE(pass1.size() == kIterations);
        REQUIRE(pass2.size() == kIterations);
        CHECK(pass1 == pass2);
    }

    // Assert: zero GDI or USER object leak after loader destruction
    CHECK_EQ(::GetGuiResources(proc, GR_GDIOBJECTS), base_gdi);
    CHECK_EQ(::GetGuiResources(proc, GR_USEROBJECTS), base_user);
}

TEST(Slice31_FontLoader, GdiOnlyLoadThenDirectWriteFormatNeverPairsBundledFamilyWithSystemCollection) {
    // Arrange
    const std::wstring fonts_dir = resolve_bundled_fonts_dir();
    REQUIRE(!fonts_dir.empty());

    auto factory = create_dwrite_factory();
    REQUIRE(static_cast<bool>(factory));

    // Act: GDI-only load with nullptr IDWriteFactory
    ui::FontLoader loader{};
    REQUIRE(loader.load_from_dir(nullptr, fonts_dir));

    CHECK(loader.using_bundled_fonts());
    CHECK_EQ(loader.loaded_font_count(), static_cast<std::size_t>(5));
    CHECK(loader.dwrite_collection() == nullptr);
    CHECK(loader.sans_family_name() == L"Segoe UI");
    CHECK(loader.mono_family_name() == L"Consolas");
    CHECK(static_cast<bool>(loader.create_gdi_font(false, 16.0f, 1.0f)));

    // Assert: without a private DirectWrite collection, formats must use fallback families
    auto fmt_sans = loader.create_text_format(factory.get(), false, 16.0f);
    auto fmt_mono = loader.create_text_format(factory.get(), true, 16.0f);
    REQUIRE(static_cast<bool>(fmt_sans));
    REQUIRE(static_cast<bool>(fmt_mono));
    CHECK(get_format_family_name(fmt_sans.get()) == L"Segoe UI");
    CHECK(get_format_family_name(fmt_mono.get()) == L"Consolas");

    // Upgrade to full GDI + DirectWrite load and verify bundled private collection binding
    REQUIRE(loader.load_from_dir(factory.get(), fonts_dir));
    REQUIRE(loader.dwrite_collection() != nullptr);

    auto upgraded_sans = loader.create_text_format(factory.get(), false, 16.0f);
    auto upgraded_mono = loader.create_text_format(factory.get(), true, 16.0f);
    REQUIRE(static_cast<bool>(upgraded_sans));
    REQUIRE(static_cast<bool>(upgraded_mono));
    CHECK(get_format_collection(upgraded_sans.get()).get() == loader.dwrite_collection());
    CHECK(get_format_family_name(upgraded_sans.get()) == L"IBM Plex Sans");
    CHECK(get_format_collection(upgraded_mono.get()).get() == loader.dwrite_collection());
    CHECK(get_format_family_name(upgraded_mono.get()) == L"IBM Plex Mono");
}

TEST(Slice31_FontLoader, CreateGdiFontLargeFiniteSizeDoesNotOverflowToMinusOne) {
    // Arrange
    ui::FontLoader loader{};

    // Act: probe huge finite explicit size and huge finite base body size
    auto h1 = loader.create_gdi_font(false, 1e10f, 1.0f);
    loader.set_base_body_font_dip(std::numeric_limits<float>::max());
    auto h2 = loader.create_gdi_font(false, 0.0f, 1.0f);

    // Assert: pixel height must never wrap through LLP64 std::lround -> INT_MIN -> -1
    REQUIRE(static_cast<bool>(h1));
    REQUIRE(static_cast<bool>(h2));

    LOGFONTW lf1{};
    LOGFONTW lf2{};
    REQUIRE(::GetObjectW(h1.get(), sizeof(LOGFONTW), &lf1) == static_cast<int>(sizeof(LOGFONTW)));
    REQUIRE(::GetObjectW(h2.get(), sizeof(LOGFONTW), &lf2) == static_cast<int>(sizeof(LOGFONTW)));
    CHECK(lf1.lfHeight < -16);
    CHECK(lf2.lfHeight < -16);
}

TEST(Slice31_FontLoader, CreateGdiFontMonoResolvesBundledIbmPlexMonoFace) {
    // Arrange
    auto factory = create_dwrite_factory();
    REQUIRE(static_cast<bool>(factory));

    ui::FontLoader loader{};
    REQUIRE(loader.load_default(factory.get()));

    platform::UniqueMemoryDc dc(::CreateCompatibleDC(nullptr));
    REQUIRE(static_cast<bool>(dc));

    // Act: select bundled monospace GDI HFONT into a memory DC and read actual resolved face name
    auto gdi_mono = loader.create_gdi_font(true, 16.0f, 1.0f, FW_MEDIUM, false);
    REQUIRE(static_cast<bool>(gdi_mono));

    HGDIOBJ old_font = ::SelectObject(dc.get(), gdi_mono.get());
    wchar_t face_buf[LF_FACESIZE]{};
    const int face_len = ::GetTextFaceW(dc.get(), LF_FACESIZE, face_buf);
    ::SelectObject(dc.get(), old_font);

    REQUIRE(face_len > 0);
    const std::wstring_view resolved_face(face_buf);
    // Assert: GDI must resolve to bundled IBM Plex Mono (e.g. "IBM Plex Mono Medium"), not a fallback like Courier New
    CHECK(resolved_face.find(L"IBM Plex Mono") != std::wstring_view::npos);
}

TEST(Slice31_FontLoader, RelativePathCwdChangeUnloadsCleanlyAndExtendedLengthPathLoads) {
    const std::wstring fonts_dir = resolve_bundled_fonts_dir();
    REQUIRE(!fonts_dir.empty());

    auto factory = create_dwrite_factory();
    REQUIRE(static_cast<bool>(factory));

    ScopedTempDir workspace(L"RelFonts");
    REQUIRE(workspace.ok());
    const std::wstring rel_sub = workspace.create_subdir(L"rel_fonts");
    const std::wstring other_dir = workspace.create_subdir(L"other_cwd");
    REQUIRE(!rel_sub.empty());
    REQUIRE(!other_dir.empty());

    for (const std::wstring_view fname : ui::kBundledFontFilenames) {
        const std::wstring src = join_path(fonts_dir, fname);
        const std::wstring dst = join_path(rel_sub, fname);
        REQUIRE(::CopyFileW(src.c_str(), dst.c_str(), FALSE) != FALSE);
    }

    // Phase 1: Load via relative path, change CWD, unload(), and confirm zero FR_PRIVATE leak.
    {
        ScopedCurrentDirectory cwd_guard{};
        REQUIRE(cwd_guard.ok());
        REQUIRE(::SetCurrentDirectoryW(workspace.path().c_str()) != FALSE);

        ui::FontLoader loader{};
        REQUIRE(loader.load_from_dir(factory.get(), L"rel_fonts"));
        CHECK_EQ(loader.loaded_font_count(), static_cast<std::size_t>(5));

        // Simulate GetOpenFileNameW / GetSaveFileNameW changing process CWD before unload().
        REQUIRE(::SetCurrentDirectoryW(other_dir.c_str()) != FALSE);
        loader.unload();

        // Every FR_PRIVATE registration must already be removed (extra RemoveFontResourceExW == FALSE).
        for (const std::wstring_view fname : ui::kBundledFontFilenames) {
            const std::wstring abs_font = join_path(rel_sub, fname);
            CHECK(::RemoveFontResourceExW(abs_font.c_str(), FR_PRIVATE, nullptr) == FALSE);
        }
    }

    // Phase 2: Load via extended-length \\?\<abs_path> prefix cleanly.
    {
        ui::FontLoader loader{};
        const std::wstring extended_dir = L"\\\\?\\" + rel_sub + L"\\";
        REQUIRE(loader.load_from_dir(factory.get(), extended_dir));
        CHECK(loader.using_bundled_fonts());
        CHECK_EQ(loader.loaded_font_count(), static_cast<std::size_t>(5));
        CHECK(loader.dwrite_collection() != nullptr);
        CHECK(loader.sans_family_name() == L"IBM Plex Sans");
        CHECK(loader.mono_family_name() == L"IBM Plex Mono");
        loader.unload();

        for (const std::wstring_view fname : ui::kBundledFontFilenames) {
            const std::wstring abs_font = join_path(rel_sub, fname);
            CHECK(::RemoveFontResourceExW(abs_font.c_str(), FR_PRIVATE, nullptr) == FALSE);
        }
    }
}

TEST(Slice31_FontLoader, PartialSansOnlyMediumAndBoldBundlesResolveGdiFacesCleanly) {
    const std::wstring fonts_dir = resolve_bundled_fonts_dir();
    REQUIRE(!fonts_dir.empty());

    auto factory = create_dwrite_factory();
    REQUIRE(static_cast<bool>(factory));

    platform::UniqueMemoryDc dc(::CreateCompatibleDC(nullptr));
    REQUIRE(static_cast<bool>(dc));

    auto query_face = [&](HFONT font) -> std::wstring {
        HGDIOBJ old = ::SelectObject(dc.get(), font);
        wchar_t buf[LF_FACESIZE]{};
        const int len = ::GetTextFaceW(dc.get(), LF_FACESIZE, buf);
        ::SelectObject(dc.get(), old);
        return (len > 0) ? std::wstring(buf) : std::wstring{};
    };

    // Case A: Medium-only Sans bundle (no Bold, no Mono).
    {
        ScopedTempDir med_dir(L"SansMedOnly");
        REQUIRE(med_dir.ok());
        REQUIRE(::CopyFileW(join_path(fonts_dir, L"IBMPlexSans-Medium.ttf").c_str(),
                            join_path(med_dir.path(), L"IBMPlexSans-Medium.ttf").c_str(),
                            FALSE) != FALSE);

        ui::FontLoader loader{};
        REQUIRE(loader.load_from_dir(factory.get(), med_dir.path()));
        CHECK_EQ(loader.loaded_font_count(), static_cast<std::size_t>(1));
        CHECK(loader.sans_family_name() == L"IBM Plex Sans");
        CHECK(loader.mono_family_name() == L"Consolas");

        auto med_font = loader.create_gdi_font(false, 16.0f, 1.0f, FW_MEDIUM, false);
        auto bold_req_font = loader.create_gdi_font(false, 16.0f, 1.0f, FW_BOLD, false);
        REQUIRE(static_cast<bool>(med_font));
        REQUIRE(static_cast<bool>(bold_req_font));
        CHECK(query_face(med_font.get()) == L"IBM Plex Sans Medium");
        CHECK(query_face(bold_req_font.get()) == L"IBM Plex Sans Medium");
    }

    // Case B: Bold-only Sans bundle (no Medium, no Mono).
    {
        ScopedTempDir bold_dir(L"SansBoldOnly");
        REQUIRE(bold_dir.ok());
        REQUIRE(::CopyFileW(join_path(fonts_dir, L"IBMPlexSans-Bold.ttf").c_str(),
                            join_path(bold_dir.path(), L"IBMPlexSans-Bold.ttf").c_str(),
                            FALSE) != FALSE);

        ui::FontLoader loader{};
        REQUIRE(loader.load_from_dir(factory.get(), bold_dir.path()));
        CHECK_EQ(loader.loaded_font_count(), static_cast<std::size_t>(1));
        CHECK(loader.sans_family_name() == L"IBM Plex Sans");
        CHECK(loader.mono_family_name() == L"Consolas");

        auto med_req_font = loader.create_gdi_font(false, 16.0f, 1.0f, FW_MEDIUM, false);
        auto bold_font = loader.create_gdi_font(false, 16.0f, 1.0f, FW_BOLD, false);
        REQUIRE(static_cast<bool>(med_req_font));
        REQUIRE(static_cast<bool>(bold_font));
        CHECK(query_face(med_req_font.get()) == L"IBM Plex Sans");
        CHECK(query_face(bold_font.get()) == L"IBM Plex Sans");
    }
}
