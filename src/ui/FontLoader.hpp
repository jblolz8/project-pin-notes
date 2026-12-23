#pragma once

#include "platform/Win32Handles.hpp"
#include "ui/Theme.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dwrite.h>

#include <array>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace pin_notes::ui {

inline constexpr std::array<std::wstring_view, 5> kBundledFontFilenames = {
    L"IBMPlexSans-Medium.ttf",
    L"IBMPlexSans-MediumItalic.ttf",
    L"IBMPlexSans-Bold.ttf",
    L"IBMPlexSans-BoldItalic.ttf",
    L"IBMPlexMono-Medium.ttf",
};

inline constexpr std::wstring_view kBundledSansFamilyName = L"IBM Plex Sans";
inline constexpr std::wstring_view kBundledMonoFamilyName = L"IBM Plex Mono";
inline constexpr std::wstring_view kBundledGdiSansMediumFamilyName = L"IBM Plex Sans Medium";
inline constexpr std::wstring_view kBundledGdiSansBoldFamilyName = L"IBM Plex Sans";
inline constexpr std::wstring_view kBundledGdiMonoMediumFamilyName = L"IBM Plex Mono Medium";
inline constexpr std::wstring_view kFallbackSansFamilyName = L"Segoe UI";
inline constexpr std::wstring_view kFallbackMonoFamilyName = L"Consolas";

// Move-only RAII private font loader for bundled IBM Plex static .ttf files.
// Registers fonts privately with GDI (FR_PRIVATE) and builds a disk-backed DirectWrite
// IDWriteFontCollection1 without system-wide installation or heap-copying font bytes.
class FontLoader {
public:
    FontLoader() noexcept = default;
    ~FontLoader() noexcept;

    FontLoader(const FontLoader&) = delete;
    FontLoader& operator=(const FontLoader&) = delete;

    FontLoader(FontLoader&& other) noexcept;
    FontLoader& operator=(FontLoader&& other) noexcept;

    // Resolves <exe_dir>\assets\fonts\ (with dev-build fallback <exe_dir>\..\assets\fonts\)
    // and loads the 5 pinned static IBM Plex .ttf files.
    bool load_default(IDWriteFactory* dwrite_factory);

    // Loads the 5 pinned static IBM Plex .ttf files from fonts_dir.
    // Falls back cleanly to system fonts (Segoe UI / Consolas) if unavailable or invalid.
    bool load_from_dir(IDWriteFactory* dwrite_factory, std::wstring_view fonts_dir);

    // Removes all FR_PRIVATE GDI registrations and releases the DirectWrite collection.
    void unload() noexcept;

    IDWriteFontCollection* dwrite_collection() const noexcept;
    std::wstring_view sans_family_name() const noexcept;
    std::wstring_view mono_family_name() const noexcept;
    bool using_bundled_fonts() const noexcept;
    std::size_t loaded_font_count() const noexcept;
    float base_body_font_dip() const noexcept;
    void set_base_body_font_dip(float size_dip) noexcept;

    platform::UniqueComPtr<IDWriteTextFormat> create_text_format(
        IDWriteFactory* dwrite_factory,
        bool monospace,
        float size_dip,
        DWRITE_FONT_WEIGHT weight = DWRITE_FONT_WEIGHT_MEDIUM,
        DWRITE_FONT_STYLE style = DWRITE_FONT_STYLE_NORMAL,
        std::wstring_view locale = L"en-us") const;

    platform::UniqueGdiObject<HFONT> create_gdi_font(
        bool monospace,
        float size_dip,
        float dpi_scale,
        int weight = FW_MEDIUM,
        bool italic = false) const noexcept;

private:
    std::vector<std::wstring> registered_gdi_paths_;
    platform::UniqueComPtr<IDWriteFontCollection> dwrite_collection_{};
    std::size_t loaded_font_count_ = 0;
    bool sans_loaded_ = false;
    bool mono_loaded_ = false;
    bool gdi_sans_medium_loaded_ = false;
    bool gdi_sans_bold_loaded_ = false;
    float base_body_font_dip_ = kMinBaseBodyFontDip;
};

}  // namespace pin_notes::ui
