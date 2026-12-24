#include "ui/FontLoader.hpp"

#include "platform/StartupRegistry.hpp"

#include <dwrite_3.h>

#include <algorithm>
#include <cmath>
#include <utility>

namespace pin_notes::ui {

namespace {

enum class BundledFontRole {
    SansMedium,
    SansBold,
    MonoMedium,
};

struct BundledFontSpec {
    std::wstring_view filename;
    BundledFontRole role;
};

constexpr std::array<BundledFontSpec, 5> kBundledFontSpecs = {{
    {kBundledFontFilenames[0], BundledFontRole::SansMedium},
    {kBundledFontFilenames[1], BundledFontRole::SansMedium},
    {kBundledFontFilenames[2], BundledFontRole::SansBold},
    {kBundledFontFilenames[3], BundledFontRole::SansBold},
    {kBundledFontFilenames[4], BundledFontRole::MonoMedium},
}};

bool has_embedded_nul(std::wstring_view text) noexcept {
    return text.find(L'\0') != std::wstring_view::npos;
}

bool is_ascii_alpha(wchar_t c) noexcept {
    return (c >= L'A' && c <= L'Z') || (c >= L'a' && c <= L'z');
}

bool is_drive_root_path(std::wstring_view path) noexcept {
    if (path.size() == 3 && is_ascii_alpha(path[0]) && path[1] == L':' && path[2] == L'\\') {
        return true;
    }
    if (path.size() == 7 && path.compare(0, 4, L"\\\\?\\") == 0 && is_ascii_alpha(path[4]) &&
        path[5] == L':' && path[6] == L'\\') {
        return true;
    }
    return false;
}

std::wstring canonicalize_dir_path(std::wstring_view raw_dir) {
    std::wstring normalized(raw_dir);
    for (wchar_t& c : normalized) {
        if (c == L'/') {
            c = L'\\';
        }
    }

    // Resolve relative paths into absolute paths so RemoveFontResourceExW in unload()
    // remains invariant to process CWD changes (e.g. GetOpenFileNameW / GetSaveFileNameW).
    std::wstring full_path;
    const DWORD needed = ::GetFullPathNameW(normalized.c_str(), 0, nullptr, nullptr);
    if (needed > 0) {
        std::wstring buf(static_cast<std::size_t>(needed), L'\0');
        const DWORD written = ::GetFullPathNameW(normalized.c_str(), needed, buf.data(), nullptr);
        if (written > 0 && written < needed) {
            buf.resize(static_cast<std::size_t>(written));
            full_path = std::move(buf);
        }
    }
    if (full_path.empty()) {
        full_path = std::move(normalized);
    }

    while (full_path.size() > 1 && full_path.back() == L'\\' && !is_drive_root_path(full_path)) {
        full_path.pop_back();
    }
    return full_path;
}

bool is_existing_directory(const std::wstring& path) noexcept {
    if (path.empty()) {
        return false;
    }
    const DWORD attrs = ::GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

bool is_existing_file(const std::wstring& path) noexcept {
    if (path.empty()) {
        return false;
    }
    const DWORD attrs = ::GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

std::wstring parent_directory_of(std::wstring_view path) {
    if (path.empty()) {
        return {};
    }
    std::wstring norm(path);
    for (wchar_t& c : norm) {
        if (c == L'/') {
            c = L'\\';
        }
    }
    while (norm.size() > 1 && norm.back() == L'\\') {
        norm.pop_back();
    }
    const std::size_t sep = norm.find_last_of(L'\\');
    if (sep == std::wstring::npos || sep == 0) {
        return {};
    }
    return norm.substr(0, sep);
}

bool collection_has_family(IDWriteFontCollection* collection, const wchar_t* family_name) noexcept {
    if (collection == nullptr || family_name == nullptr) {
        return false;
    }
    UINT32 index = 0;
    BOOL exists = FALSE;
    const HRESULT hr = collection->FindFamilyName(family_name, &index, &exists);
    return SUCCEEDED(hr) && exists != FALSE;
}

}  // namespace

FontLoader::~FontLoader() noexcept {
    unload();
}

FontLoader::FontLoader(FontLoader&& other) noexcept
    : registered_gdi_paths_(std::move(other.registered_gdi_paths_)),
      dwrite_collection_(std::move(other.dwrite_collection_)),
      loaded_font_count_(other.loaded_font_count_),
      sans_loaded_(other.sans_loaded_),
      mono_loaded_(other.mono_loaded_),
      gdi_sans_medium_loaded_(other.gdi_sans_medium_loaded_),
      gdi_sans_bold_loaded_(other.gdi_sans_bold_loaded_),
      base_body_font_dip_(other.base_body_font_dip_) {
    other.registered_gdi_paths_.clear();
    other.loaded_font_count_ = 0;
    other.sans_loaded_ = false;
    other.mono_loaded_ = false;
    other.gdi_sans_medium_loaded_ = false;
    other.gdi_sans_bold_loaded_ = false;
}

FontLoader& FontLoader::operator=(FontLoader&& other) noexcept {
    if (this != &other) {
        unload();
        registered_gdi_paths_ = std::move(other.registered_gdi_paths_);
        dwrite_collection_ = std::move(other.dwrite_collection_);
        loaded_font_count_ = other.loaded_font_count_;
        sans_loaded_ = other.sans_loaded_;
        mono_loaded_ = other.mono_loaded_;
        gdi_sans_medium_loaded_ = other.gdi_sans_medium_loaded_;
        gdi_sans_bold_loaded_ = other.gdi_sans_bold_loaded_;
        base_body_font_dip_ = other.base_body_font_dip_;

        other.registered_gdi_paths_.clear();
        other.loaded_font_count_ = 0;
        other.sans_loaded_ = false;
        other.mono_loaded_ = false;
        other.gdi_sans_medium_loaded_ = false;
        other.gdi_sans_bold_loaded_ = false;
    }
    return *this;
}

bool FontLoader::load_default(IDWriteFactory* dwrite_factory) {
    unload();

    const std::wstring exe_path = platform::get_current_exe_path();
    const std::wstring exe_dir = parent_directory_of(exe_path);
    if (exe_dir.empty()) {
        return false;
    }

    const std::wstring primary_dir = exe_dir + L"\\assets\\fonts";
    if (is_existing_directory(primary_dir) && load_from_dir(dwrite_factory, primary_dir)) {
        return true;
    }

    const std::wstring parent_dir = parent_directory_of(exe_dir);
    if (!parent_dir.empty()) {
        const std::wstring dev_fallback_dir = parent_dir + L"\\assets\\fonts";
        if (is_existing_directory(dev_fallback_dir) &&
            load_from_dir(dwrite_factory, dev_fallback_dir)) {
            return true;
        }
    }

    unload();
    return false;
}

bool FontLoader::load_from_dir(IDWriteFactory* dwrite_factory, std::wstring_view fonts_dir) {
    unload();

    if (fonts_dir.empty() || has_embedded_nul(fonts_dir)) {
        return false;
    }

    const std::wstring dir = canonicalize_dir_path(fonts_dir);
    if (!is_existing_directory(dir)) {
        return false;
    }

    struct RegisteredFontEntry {
        std::wstring path;
        BundledFontRole role;
    };

    std::vector<RegisteredFontEntry> registered_entries;
    registered_entries.reserve(kBundledFontSpecs.size());
    registered_gdi_paths_.reserve(kBundledFontSpecs.size());
    bool gdi_sans_medium_loaded = false;
    bool gdi_sans_bold_loaded = false;
    bool gdi_mono_loaded = false;

    for (const BundledFontSpec& spec : kBundledFontSpecs) {
        const std::wstring full_path =
            (dir.back() == L'\\') ? (dir + std::wstring(spec.filename))
                                  : (dir + L"\\" + std::wstring(spec.filename));
        if (!is_existing_file(full_path)) {
            continue;
        }
        const int added = ::AddFontResourceExW(full_path.c_str(), FR_PRIVATE, nullptr);
        if (added > 0) {
            registered_gdi_paths_.push_back(full_path);
            registered_entries.push_back(RegisteredFontEntry{full_path, spec.role});
            switch (spec.role) {
                case BundledFontRole::SansMedium:
                    gdi_sans_medium_loaded = true;
                    break;
                case BundledFontRole::SansBold:
                    gdi_sans_bold_loaded = true;
                    break;
                case BundledFontRole::MonoMedium:
                    gdi_mono_loaded = true;
                    break;
            }
        }
    }

    if (registered_gdi_paths_.empty()) {
        unload();
        return false;
    }

    if (dwrite_factory == nullptr) {
        loaded_font_count_ = registered_gdi_paths_.size();
        sans_loaded_ = gdi_sans_medium_loaded || gdi_sans_bold_loaded;
        mono_loaded_ = gdi_mono_loaded;
        gdi_sans_medium_loaded_ = gdi_sans_medium_loaded;
        gdi_sans_bold_loaded_ = gdi_sans_bold_loaded;
        return true;
    }

    // Build a private disk-backed DirectWrite IDWriteFontCollection1 via IDWriteFactory5.
    platform::UniqueComPtr<IDWriteFactory5> factory5{};
    HRESULT hr = dwrite_factory->QueryInterface(__uuidof(IDWriteFactory5), factory5.put_void());
    if (FAILED(hr) || !factory5) {
        unload();
        return false;
    }

    platform::UniqueComPtr<IDWriteFontSetBuilder1> builder{};
    hr = factory5->CreateFontSetBuilder(builder.put());
    if (FAILED(hr) || !builder) {
        unload();
        return false;
    }

    std::vector<std::wstring> active_paths;
    active_paths.reserve(registered_entries.size());
    bool surviving_sans_medium = false;
    bool surviving_sans_bold = false;
    for (RegisteredFontEntry& entry : registered_entries) {
        platform::UniqueComPtr<IDWriteFontFile> font_file{};
        hr = factory5->CreateFontFileReference(entry.path.c_str(), nullptr, font_file.put());
        if (SUCCEEDED(hr) && font_file && SUCCEEDED(builder->AddFontFile(font_file.get()))) {
            if (entry.role == BundledFontRole::SansMedium) {
                surviving_sans_medium = true;
            } else if (entry.role == BundledFontRole::SansBold) {
                surviving_sans_bold = true;
            }
            active_paths.push_back(std::move(entry.path));
        } else {
            ::RemoveFontResourceExW(entry.path.c_str(), FR_PRIVATE, nullptr);
        }
    }
    registered_gdi_paths_ = std::move(active_paths);

    if (registered_gdi_paths_.empty()) {
        unload();
        return false;
    }

    platform::UniqueComPtr<IDWriteFontSet> font_set{};
    hr = builder->CreateFontSet(font_set.put());
    if (FAILED(hr) || !font_set) {
        unload();
        return false;
    }

    platform::UniqueComPtr<IDWriteFontCollection1> collection1{};
    hr = factory5->CreateFontCollectionFromFontSet(font_set.get(), collection1.put());
    if (FAILED(hr) || !collection1) {
        unload();
        return false;
    }

    const bool has_sans =
        collection_has_family(collection1.get(), kBundledSansFamilyName.data());
    const bool has_mono =
        collection_has_family(collection1.get(), kBundledMonoFamilyName.data());
    if (!has_sans && !has_mono) {
        unload();
        return false;
    }

    dwrite_collection_.reset(collection1.release());
    loaded_font_count_ = registered_gdi_paths_.size();
    sans_loaded_ = has_sans;
    mono_loaded_ = has_mono;
    gdi_sans_medium_loaded_ = has_sans && surviving_sans_medium;
    gdi_sans_bold_loaded_ = has_sans && surviving_sans_bold;
    return true;
}

void FontLoader::unload() noexcept {
    for (const std::wstring& path : registered_gdi_paths_) {
        ::RemoveFontResourceExW(path.c_str(), FR_PRIVATE, nullptr);
    }
    registered_gdi_paths_.clear();
    dwrite_collection_.reset();
    loaded_font_count_ = 0;
    sans_loaded_ = false;
    mono_loaded_ = false;
    gdi_sans_medium_loaded_ = false;
    gdi_sans_bold_loaded_ = false;
}

IDWriteFontCollection* FontLoader::dwrite_collection() const noexcept {
    return dwrite_collection_.get();
}

std::wstring_view FontLoader::sans_family_name() const noexcept {
    return (dwrite_collection_ && sans_loaded_) ? kBundledSansFamilyName : kFallbackSansFamilyName;
}

std::wstring_view FontLoader::mono_family_name() const noexcept {
    return (dwrite_collection_ && mono_loaded_) ? kBundledMonoFamilyName : kFallbackMonoFamilyName;
}

bool FontLoader::using_bundled_fonts() const noexcept {
    return loaded_font_count_ > 0 && (sans_loaded_ || mono_loaded_);
}

std::size_t FontLoader::loaded_font_count() const noexcept {
    return loaded_font_count_;
}

float FontLoader::base_body_font_dip() const noexcept {
    return base_body_font_dip_;
}

void FontLoader::set_base_body_font_dip(float size_dip) noexcept {
    if (!std::isfinite(size_dip) || size_dip < kMinBaseBodyFontDip) {
        base_body_font_dip_ = kMinBaseBodyFontDip;
        return;
    }
    base_body_font_dip_ = size_dip;
}

platform::UniqueComPtr<IDWriteTextFormat> FontLoader::create_text_format(
    IDWriteFactory* dwrite_factory,
    bool monospace,
    float size_dip,
    DWRITE_FONT_WEIGHT weight,
    DWRITE_FONT_STYLE style,
    std::wstring_view locale) const {
    if (dwrite_factory == nullptr) {
        return {};
    }

    const float effective_size =
        (std::isfinite(size_dip) && size_dip > 0.0f) ? size_dip : base_body_font_dip_;
    const bool use_private_collection =
        static_cast<bool>(dwrite_collection_) && (monospace ? mono_loaded_ : sans_loaded_);
    const wchar_t* family_cstr =
        monospace
            ? (use_private_collection ? kBundledMonoFamilyName.data()
                                      : kFallbackMonoFamilyName.data())
            : (use_private_collection ? kBundledSansFamilyName.data()
                                      : kFallbackSansFamilyName.data());
    IDWriteFontCollection* collection =
        use_private_collection ? dwrite_collection_.get() : nullptr;

    const bool valid_locale = !locale.empty() && !has_embedded_nul(locale);
    const std::wstring locale_str(valid_locale ? locale : std::wstring_view(L"en-us"));

    platform::UniqueComPtr<IDWriteTextFormat> format{};
    const HRESULT hr = dwrite_factory->CreateTextFormat(
        family_cstr, collection, weight, style, DWRITE_FONT_STRETCH_NORMAL,
        effective_size, locale_str.c_str(), format.put());
    if (FAILED(hr)) {
        return {};
    }
    return format;
}

platform::UniqueGdiObject<HFONT> FontLoader::create_gdi_font(bool monospace,
                                                             float size_dip,
                                                             float dpi_scale,
                                                             int weight,
                                                             bool italic) const noexcept {
    const float scale = (std::isfinite(dpi_scale) && dpi_scale > 0.0f) ? dpi_scale : 1.0f;
    const float effective_size =
        (std::isfinite(size_dip) && size_dip > 0.0f) ? size_dip : base_body_font_dip_;
    // Cap below RICHEDIT50W's safe twip/line-metric ceiling so extreme sizes/DPIs cannot trigger
    // internal msftedit.dll overflow exceptions when passed via WM_SETFONT.
    constexpr int kMaxGdiFontPx = 1024;
    const int pixel_height = -std::clamp(dip_to_px(effective_size, scale), 1, kMaxGdiFontPx);

    // GDI matches OpenType Name ID 1 (Win32 family name), not DirectWrite typographic Name ID 16:
    // IBMPlexMono-Medium.ttf -> "IBM Plex Mono Medium",
    // IBMPlexSans-Medium[Italic].ttf -> "IBM Plex Sans Medium",
    // IBMPlexSans-Bold[Italic].ttf -> "IBM Plex Sans".
    const wchar_t* family_cstr = nullptr;
    if (monospace) {
        family_cstr =
            mono_loaded_ ? kBundledGdiMonoMediumFamilyName.data() : kFallbackMonoFamilyName.data();
    } else if (!sans_loaded_) {
        family_cstr = kFallbackSansFamilyName.data();
    } else if (weight >= FW_SEMIBOLD) {
        family_cstr = gdi_sans_bold_loaded_ ? kBundledGdiSansBoldFamilyName.data()
                                            : kBundledGdiSansMediumFamilyName.data();
    } else {
        family_cstr = gdi_sans_medium_loaded_ ? kBundledGdiSansMediumFamilyName.data()
                                              : kBundledGdiSansBoldFamilyName.data();
    }

    const DWORD pitch_and_family =
        monospace ? static_cast<DWORD>(FIXED_PITCH | FF_MODERN)
                  : static_cast<DWORD>(DEFAULT_PITCH | FF_SWISS);

    return platform::UniqueGdiObject<HFONT>(::CreateFontW(
        pixel_height, 0, 0, 0, weight, italic ? TRUE : FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        pitch_and_family, family_cstr));
}

}  // namespace pin_notes::ui
