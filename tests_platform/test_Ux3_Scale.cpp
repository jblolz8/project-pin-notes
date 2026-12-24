#include "TestFramework.hpp"
#include "PlatformTestHelpers.hpp"

#include "core/FileSyncPolicy.hpp"
#include "core/NoteStore.hpp"
#include "core/NoteTypes.hpp"
#include "core/SessionPersistence.hpp"
#include "core/TextUtils.hpp"
#include "platform/AppPaths.hpp"
#include "platform/Utf8Win32.hpp"
#include "ui/AppCoordinator.hpp"
#include "ui/BorderlessChrome.hpp"
#include "ui/MainWindow.hpp"
#include "ui/MarkdownRenderer.hpp"
#include "ui/NotePaneView.hpp"
#include "ui/PopOutWindow.hpp"
#include "ui/Theme.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using namespace pin_notes;

constexpr COLORREF kViewOnlyLockInk = RGB(10, 36, 106);
constexpr COLORREF kReadOnlyLockInk = RGB(128, 0, 0);
constexpr COLORREF kSelectedRowInk = RGB(255, 255, 255);

constexpr const char* kLockOpenGrid[10] = {
    "....####..",
    "...#....#.",
    "........#.",
    ".########.",
    ".#......#.",
    ".#..##..#.",
    ".#......#.",
    ".########.",
    "..........",
    "..........",
};

constexpr const char* kLockClosedGrid[10] = {
    "...####...",
    "..#....#..",
    "..#....#..",
    ".########.",
    ".###..###.",
    ".###..###.",
    ".########.",
    ".########.",
    "..........",
    "..........",
};

struct InMemorySessionStore {
    std::map<std::string, std::string> files;
    std::size_t manifest_write_count = 0;
    std::size_t temp_write_count = 0;

    core::SessionIO make_io() {
        core::SessionIO io{};
        io.read_bytes = [this](std::string_view rel_path) -> std::optional<std::string> {
            const auto it = files.find(std::string(rel_path));
            if (it == files.end()) {
                return std::nullopt;
            }
            return it->second;
        };
        io.write_atomic = [this](std::string_view rel_path, std::string_view bytes) -> bool {
            files[std::string(rel_path)] = std::string(bytes);
            if (rel_path == core::kSessionManifestRelPath) {
                ++manifest_write_count;
            } else if (rel_path.rfind("temp/", 0) == 0) {
                ++temp_write_count;
            }
            return true;
        };
        io.remove = [this](std::string_view rel_path) -> bool {
            files.erase(std::string(rel_path));
            return true;
        };
        return io;
    }

    std::optional<std::string> manifest() const {
        const auto it = files.find(std::string(core::kSessionManifestRelPath));
        if (it == files.end()) {
            return std::nullopt;
        }
        return it->second;
    }
};

ui::CoordinatorServices make_sandboxed_services(InMemorySessionStore& store,
                                                std::uint64_t& tick) {
    ui::CoordinatorServices services{};
    services.session_io = store.make_io();
    services.is_startup_enabled = []() { return false; };
    services.set_startup_enabled = [](bool, std::wstring_view) { return false; };
    services.get_exe_path = []() { return std::wstring(L"C:\\PinNotesTest\\PinNotes.exe"); };
    services.show_message_box = [](HWND, std::wstring_view, std::wstring_view, UINT) {};
    services.open_hyperlink = [](std::string_view) { return true; };
    services.now_ms = [&tick]() -> std::uint64_t {
        tick += 10;
        return tick;
    };
    services.enable_tray = false;
    services.enable_file_watcher = false;
    return services;
}

struct GuiResourceSnapshot {
    DWORD gdi = 0;
    DWORD user = 0;
};

GuiResourceSnapshot capture_gui_resources() noexcept {
    HANDLE self = ::GetCurrentProcess();
    return GuiResourceSnapshot{
        ::GetGuiResources(self, GR_GDIOBJECTS),
        ::GetGuiResources(self, GR_USEROBJECTS),
    };
}

bool is_empty_rect(const RECT& r) noexcept {
    return r.right <= r.left || r.bottom <= r.top;
}

bool is_nonempty_ordered_rect(const RECT& r) noexcept {
    return r.left < r.right && r.top < r.bottom;
}

bool rects_overlap(const RECT& a, const RECT& b) noexcept {
    RECT inter{};
    return ::IntersectRect(&inter, &a, &b) != FALSE && is_nonempty_ordered_rect(inter);
}

bool rect_inside(const RECT& inner, const RECT& outer) noexcept {
    return inner.left >= outer.left && inner.top >= outer.top && inner.right <= outer.right &&
           inner.bottom <= outer.bottom;
}

bool rect_equal(const RECT& a, const RECT& b) noexcept {
    return a.left == b.left && a.top == b.top && a.right == b.right && a.bottom == b.bottom;
}

std::wstring get_window_text_w(HWND hwnd) {
    if (hwnd == nullptr || ::IsWindow(hwnd) == FALSE) {
        return {};
    }
    const int len = ::GetWindowTextLengthW(hwnd);
    if (len <= 0) {
        return {};
    }
    std::wstring text(static_cast<std::size_t>(len) + 1u, L'\0');
    const int got = ::GetWindowTextW(hwnd, text.data(), len + 1);
    text.resize(static_cast<std::size_t>(std::max(0, got)));
    return text;
}

std::wstring expected_main_caption(const core::NoteRecord* rec) {
    std::wstring caption = L"Pin Notes";
    if (rec != nullptr) {
        if (auto conv = platform::utf8_to_wide(core::format_note_full_display_title(*rec));
            conv.has_value() && !conv->empty()) {
            caption += L" \u2014 ";
            caption += *conv;
        }
    }
    return caption;
}

std::wstring expected_popout_caption(const core::NoteRecord* rec) {
    if (rec == nullptr) {
        return L"Pin Notes";
    }
    std::wstring caption;
    if (auto conv = platform::utf8_to_wide(core::format_note_full_display_title(*rec));
        conv.has_value() && !conv->empty()) {
        caption = std::move(*conv);
    } else {
        caption = L"Pin Notes";
    }
    if (rec->sync.dirty) {
        caption += L" *";
    }
    if (rec->sync.missing) {
        caption += L" [Missing]";
    }
    return caption;
}

std::string replace_all(std::string s, std::string_view from, std::string_view to) {
    if (from.empty()) {
        return s;
    }
    std::size_t pos = 0;
    while ((pos = s.find(from, pos)) != std::string::npos) {
        s.replace(pos, from.size(), to);
        pos += to.size();
    }
    return s;
}

std::string escape_manifest_value_basic(std::string_view value) {
    std::string out;
    out.reserve(value.size() + 8);
    for (char c : value) {
        switch (c) {
            case '\\':
                out.append("\\\\");
                break;
            case '\n':
                out.append("\\n");
                break;
            case '\r':
                out.append("\\r");
                break;
            case '\t':
                out.append("\\t");
                break;
            case '=':
                out.append("\\=");
                break;
            default:
                out.push_back(c);
                break;
        }
    }
    return out;
}

std::string normalize_manifest_root(std::string manifest, std::string_view root_utf8) {
    const std::string escaped_root = escape_manifest_value_basic(root_utf8);
    manifest = replace_all(std::move(manifest), escaped_root, "<ROOT>");
    manifest = replace_all(std::move(manifest), root_utf8, "<ROOT>");
    return manifest;
}

std::string ascii_uppercase_copy(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        if (c >= 'a' && c <= 'z') {
            c = static_cast<char>(c - 'a' + 'A');
        }
    }
    return out;
}

std::string slash_to_forward_copy(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        if (c == '\\') {
            c = '/';
        }
    }
    return out;
}

std::optional<std::size_t> find_first_checkbox_mark_offset(std::string_view body) noexcept {
    const std::size_t pos = body.find("- [");
    if (pos == std::string_view::npos || pos + 4 >= body.size()) {
        return std::nullopt;
    }
    if (body[pos + 4] != ']') {
        return std::nullopt;
    }
    const char mark = body[pos + 3];
    if (mark != ' ' && mark != 'x' && mark != 'X') {
        return std::nullopt;
    }
    return pos + 3;
}

std::string make_mixed_alias_512_codepoints() {
    // 16 code points per cycle: 8 ASCII + 2 CJK + 2 emoji + 4 ASCII = 16; 32 * 16 = 512.
    constexpr std::string_view kChunk =
        "Note_01-\xE7\xAC\x94\xE8\xAE\xB0\xF0\x9F\x93\x8C\xF0\x9F\x94\x92_XY|";
    std::string out;
    out.reserve(kChunk.size() * 32u);
    for (int i = 0; i < 32; ++i) {
        out.append(kChunk);
    }
    return out;
}

class OffscreenDib {
public:
    OffscreenDib(int width, int height) : width_(width), height_(height) {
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
        bmi.bmiHeader.biHeight = -height;  // Top-down 32bpp BGRA DIB
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;

        void* raw_bits = nullptr;
        bmp_.reset(::CreateDIBSection(dc_.get(), &bmi, DIB_RGB_COLORS, &raw_bits, nullptr, 0));
        if (!bmp_ || raw_bits == nullptr) {
            bmp_.reset();
            dc_.reset();
            return;
        }
        old_bmp_ = ::SelectObject(dc_.get(), bmp_.get());
        if (old_bmp_ == nullptr || old_bmp_ == HGDI_ERROR) {
            old_bmp_ = nullptr;
            bmp_.reset();
            dc_.reset();
            return;
        }
        bits_ = static_cast<const std::uint32_t*>(raw_bits);
    }

    ~OffscreenDib() noexcept {
        if (dc_ && old_bmp_ != nullptr) {
            ::SelectObject(dc_.get(), old_bmp_);
            old_bmp_ = nullptr;
        }
    }

    OffscreenDib(const OffscreenDib&) = delete;
    OffscreenDib& operator=(const OffscreenDib&) = delete;

    bool valid() const noexcept { return dc_ && bmp_ && bits_ != nullptr; }
    HDC dc() const noexcept { return dc_.get(); }
    int width() const noexcept { return width_; }
    int height() const noexcept { return height_; }

    COLORREF pixel_at(int x, int y) const noexcept {
        if (!valid() || x < 0 || y < 0 || x >= width_ || y >= height_) {
            return CLR_INVALID;
        }
        const std::uint32_t px = bits_[static_cast<std::size_t>(y) * static_cast<std::size_t>(width_) +
                                       static_cast<std::size_t>(x)];
        const BYTE b = static_cast<BYTE>(px & 0xFFu);
        const BYTE g = static_cast<BYTE>((px >> 8) & 0xFFu);
        const BYTE r = static_cast<BYTE>((px >> 16) & 0xFFu);
        return RGB(r, g, b);
    }

    bool has_color_in_rect(const RECT& rc, COLORREF target) const noexcept {
        const int x0 = std::clamp<int>(static_cast<int>(rc.left), 0, width_);
        const int y0 = std::clamp<int>(static_cast<int>(rc.top), 0, height_);
        const int x1 = std::clamp<int>(static_cast<int>(rc.right), 0, width_);
        const int y1 = std::clamp<int>(static_cast<int>(rc.bottom), 0, height_);
        for (int y = y0; y < y1; ++y) {
            for (int x = x0; x < x1; ++x) {
                if (pixel_at(x, y) == target) {
                    return true;
                }
            }
        }
        return false;
    }

    bool check_lock_glyph_pixels(const RECT& icon_rc,
                                 core::NoteLockMode mode,
                                 float dpi_scale,
                                 COLORREF expected_ink,
                                 bool forbid_view_ink,
                                 bool forbid_read_ink) const noexcept {
        const int rw = static_cast<int>(icon_rc.right - icon_rc.left);
        const int rh = static_cast<int>(icon_rc.bottom - icon_rc.top);
        if (rw <= 0 || rh <= 0) {
            return false;
        }
        const char* const* grid =
            (mode == core::NoteLockMode::ReadOnly) ? kLockClosedGrid : kLockOpenGrid;
        const int max_u = std::clamp(std::min(rw / 10, rh / 10), 1, 1024);
        const int u = std::clamp(ui::dip_to_px(1.0f, dpi_scale), 1, max_u);
        const int origin_x = static_cast<int>(icon_rc.left) + (rw - 10 * u) / 2;
        const int origin_y = static_cast<int>(icon_rc.top) + (rh - 10 * u) / 2;

        int stroke_count = 0;
        for (int gy = 0; gy < 10; ++gy) {
            for (int gx = 0; gx < 10; ++gx) {
                if (grid[gy][gx] != '#') {
                    continue;
                }
                const int px = origin_x + gx * u;
                const int py = origin_y + gy * u;
                const COLORREF c = pixel_at(px, py);
                if (c != expected_ink) {
                    return false;
                }
                if (forbid_view_ink && c == kViewOnlyLockInk) {
                    return false;
                }
                if (forbid_read_ink && c == kReadOnlyLockInk) {
                    return false;
                }
                ++stroke_count;
            }
        }
        return stroke_count > 0;
    }

private:
    int width_ = 0;
    int height_ = 0;
    platform::UniqueMemoryDc dc_{};
    platform::UniqueGdiObject<HBITMAP> bmp_{};
    HGDIOBJ old_bmp_ = nullptr;
    const std::uint32_t* bits_ = nullptr;
};

struct SoakInstance {
    test_platform::ScopedTempDir temp_dir;
    std::string root_utf8;
    InMemorySessionStore mem_store;
    std::uint64_t tick = 1000;
    std::unique_ptr<ui::AppCoordinator> coord;
    std::unique_ptr<ui::MainWindow> main_win;
    std::vector<core::NoteId> note_ids;
    std::vector<core::NoteId> popout_note_ids;
    int prompt_choice = IDNO;
    int idyes_disk_writes = 0;
    int opened_checkbox_writes = 0;

    explicit SoakInstance(std::wstring_view tag) : temp_dir(tag) {}

    ~SoakInstance() noexcept {
        main_win.reset();
        coord.reset();
    }

    SoakInstance(const SoakInstance&) = delete;
    SoakInstance& operator=(const SoakInstance&) = delete;

    bool init(test::TestContext& _ctx) {
        if (!temp_dir.valid()) {
            return false;
        }
        const auto root_u8 = platform::wide_to_utf8(temp_dir.path());
        if (!root_u8.has_value() || root_u8->empty()) {
            return false;
        }
        root_utf8 = *root_u8;

        coord = std::make_unique<ui::AppCoordinator>(make_sandboxed_services(mem_store, tick));
        if (!coord->init_graphics()) {
            return false;
        }
        (void)coord->load_and_hydrate_session();

        // Populate 4 Temp notes (first one reuses initial default note id=1 if present).
        const auto initial_notes = coord->store().notes();
        for (const core::NoteRecord& rec : initial_notes) {
            if (rec.kind == core::NoteKind::Temporary && note_ids.size() < 4u) {
                note_ids.push_back(rec.id);
            }
        }
        while (note_ids.size() < 4u) {
            const core::NoteId tid = coord->create_temporary_note();
            if (tid == core::kInvalidNoteId) {
                return false;
            }
            note_ids.push_back(tid);
        }
        for (std::size_t i = 0; i < 4u; ++i) {
            const std::string body =
                "- [ ] temp item " + std::to_string(i) + "\r\n- [x] done\r\nLine A\r\n";
            (void)coord->edit_note_body(note_ids[i], body);
        }
        (void)coord->flush_pending_temp_saves();

        // Populate 4 real Opened files (.md/.txt) with identical relative filenames.
        static constexpr std::array<std::wstring_view, 4> kFilenames = {
            L"opened_0.md",
            L"opened_1.md",
            L"opened_2.txt",
            L"opened_3.md",
        };
        for (std::size_t i = 0; i < kFilenames.size(); ++i) {
            const std::wstring full_path = temp_dir.path() + L"\\" + std::wstring(kFilenames[i]);
            const std::string initial_body =
                "- [ ] open item " + std::to_string(i) + "\r\n- [x] done\r\nBody " +
                std::to_string(i) + "\r\n";
            if (!test_platform::write_file_bytes(full_path, initial_body)) {
                return false;
            }
            const ui::OpenFileOutcome out = coord->open_file_from_wide_path(full_path);
            if (out.status != ui::OpenFileStatus::Ok) {
                return false;
            }
            note_ids.push_back(out.note_id);
        }

        main_win = std::make_unique<ui::MainWindow>(*coord);
        if (!main_win->create(::GetModuleHandleW(nullptr), 0, false)) {
            return false;
        }
        ui::MainWindowDialogHooks hooks{};
        hooks.prompt_confirm_yes_no = [](HWND, std::wstring_view, std::wstring_view) {
            return true;
        };
        hooks.prompt_save_discard_cancel = [this](HWND, std::wstring_view, std::wstring_view) {
            return prompt_choice;
        };
        main_win->set_dialog_hooks(std::move(hooks));

        // Create 4 hidden PopOutWindows covering both Temp & Opened, both .md & .txt.
        popout_note_ids = {note_ids[0], note_ids[1], note_ids[4], note_ids[6]};
        for (core::NoteId pid : popout_note_ids) {
            ui::PopOutWindow* pop = coord->open_or_focus_popout(pid, nullptr, false);
            if (pop == nullptr || pop->hwnd() == nullptr) {
                return false;
            }
        }
        main_win->select_note(note_ids[0]);
        CHECK_EQ(note_ids.size(), std::size_t{8});
        CHECK_EQ(coord->popout_count(), std::size_t{4});
        return true;
    }

    void check_lock_invariants(test::TestContext& _ctx) const {
        auto check_pane = [&](const ui::NotePaneView& pane) {
            const core::NoteRecord* rec = coord->store().find(pane.note_id());
            if (rec == nullptr || rec->lock_mode == core::NoteLockMode::Unlocked) {
                return;
            }
            CHECK(!pane.is_edit_mode());
            const HWND ed = pane.editor_host().hwnd();
            CHECK(ed != nullptr);
            if (ed != nullptr) {
                CHECK_EQ((::GetWindowLongPtrW(ed, GWL_STYLE) & WS_VISIBLE), LONG_PTR{0});
            }
            CHECK(is_empty_rect(pane.mode_button_rect_px()));
            CHECK(!is_empty_rect(pane.lock_badge_rect_px()));
        };

        check_pane(main_win->note_pane());
        for (core::NoteId pid : popout_note_ids) {
            const ui::PopOutWindow* pop = coord->find_popout(pid);
            if (pop != nullptr) {
                check_pane(pop->note_pane());
            }
        }
    }
};

void check_note_records_identical(test::TestContext& _ctx,
                                  const std::vector<core::NoteRecord>& a,
                                  const std::vector<core::NoteRecord>& b) {
    REQUIRE(a.size() == b.size());
    for (std::size_t i = 0; i < a.size(); ++i) {
        CHECK_EQ(a[i].id, b[i].id);
        CHECK_EQ(a[i].kind, b[i].kind);
        CHECK_EQ(a[i].lock_mode, b[i].lock_mode);
        CHECK_EQ(a[i].display_alias, b[i].display_alias);
        CHECK_EQ(a[i].title, b[i].title);
        CHECK_EQ(a[i].body, b[i].body);
        CHECK(a[i].sync == b[i].sync);
        CHECK_EQ(a[i].content_revision, b[i].content_revision);
    }
}

struct HeaderRectTuple {
    RECT left_btn{};
    RECT lock_badge{};
    RECT mode_btn{};
    RECT chapters_btn{};
};

bool tuple_equal(const HeaderRectTuple& a, const HeaderRectTuple& b) noexcept {
    return rect_equal(a.left_btn, b.left_btn) && rect_equal(a.lock_badge, b.lock_badge) &&
           rect_equal(a.mode_btn, b.mode_btn) && rect_equal(a.chapters_btn, b.chapters_btn);
}

}  // namespace

TEST(Ux3_Scale, DualInstanceMultiWindowLockAndAliasSoak_BitIdenticalAndZeroRedundantWrites) {
    auto inst_a = std::make_unique<SoakInstance>(L"Ux3SoakA");
    auto inst_b = std::make_unique<SoakInstance>(L"Ux3SoakB");
    REQUIRE(inst_a->init(_ctx));
    REQUIRE(inst_b->init(_ctx));

    static constexpr std::array<core::NoteLockMode, 3> kLockModes = {
        core::NoteLockMode::Unlocked,
        core::NoteLockMode::ViewOnly,
        core::NoteLockMode::ReadOnly,
    };
    static constexpr std::array<std::string_view, 6> kAliases = {
        "Alpha Note",
        "\xE7\xAC\x94\xE8\xAE\xB0\xF0\x9F\x93\x8C",  // 笔记📌
        "Roadmap v2.1",
        "\xE3\x83\xA1\xE3\x83\xA2\xF0\x9F\x94\x92",  // メモ🔒
        "",
        "Brief",
    };

    std::mt19937 rng(0x5A3D1337u);
    GuiResourceSnapshot baseline{};

    // Warm up one-time Win32 RICHEDIT50W first-show/focus USER resources on all windows before
    // capturing the soak baseline so lazy per-control OS init doesn't masquerade as a leak.
    auto warmup_editors = [](SoakInstance& inst) {
        inst.main_win->note_pane().set_edit_mode(inst.coord->store(), true);
        inst.main_win->note_pane().set_edit_mode(inst.coord->store(), false);
        for (core::NoteId pid : inst.popout_note_ids) {
            if (ui::PopOutWindow* pop = inst.coord->find_popout(pid); pop != nullptr) {
                pop->note_pane().set_edit_mode(inst.coord->store(), true);
                pop->note_pane().set_edit_mode(inst.coord->store(), false);
            }
        }
    };
    warmup_editors(*inst_a);
    warmup_editors(*inst_b);

    auto apply_step = [&](SoakInstance& inst, int step, std::uint32_t op, std::size_t note_idx,
                          std::uint32_t sub_val, int raw_choice, bool hit_popout_shortcut,
                          std::size_t pop_idx) {
        const core::NoteId id = inst.note_ids[note_idx];
        const core::NoteRecord* rec_before = inst.coord->store().find(id);
        REQUIRE(rec_before != nullptr);

        switch (op) {
            case 0:  // select_note
                inst.main_win->select_note(id);
                break;

            case 1: {  // edit_note_body (also prep dirty Temp or dirty Opened notes)
                const std::string next_body =
                    "- [ ] step " + std::to_string(step) + " note " + std::to_string(note_idx) +
                    "\r\n- [x] keep\r\nEdit #" + std::to_string(sub_val) + "\r\n";
                const bool was_unlocked = (rec_before->lock_mode == core::NoteLockMode::Unlocked);
                const std::uint64_t new_rev = inst.coord->edit_note_body(id, next_body);
                if (!was_unlocked) {
                    CHECK_EQ(new_rev, std::uint64_t{0});
                } else {
                    CHECK(new_rev > 0u);
                }
                break;
            }

            case 2: {  // action_set_note_lock_mode (IDYES capped <= 8 writes/inst, IDNO, IDCANCEL)
                const core::NoteLockMode target = kLockModes[sub_val % kLockModes.size()];
                const bool is_dirty_opened =
                    (rec_before->kind == core::NoteKind::Opened && rec_before->sync.dirty &&
                     target != core::NoteLockMode::Unlocked &&
                     rec_before->lock_mode != target);
                int effective_choice = raw_choice;
                if (is_dirty_opened && effective_choice == IDYES && inst.idyes_disk_writes >= 8) {
                    effective_choice = IDNO;
                }
                inst.prompt_choice = effective_choice;
                const bool was_dirty_temp =
                    (rec_before->kind == core::NoteKind::Temporary &&
                     target != core::NoteLockMode::Unlocked &&
                     inst.coord->has_pending_temp_saves());
                const std::string expected_temp_body = rec_before->body;
                const std::size_t writes_before = inst.mem_store.manifest_write_count;
                const bool same_mode = (rec_before->lock_mode == target);
                const bool ok = inst.main_win->action_set_note_lock_mode(id, target);
                if (same_mode) {
                    CHECK(ok);
                    CHECK_EQ(inst.mem_store.manifest_write_count, writes_before);
                } else if (is_dirty_opened && effective_choice == IDCANCEL) {
                    CHECK(!ok);
                    CHECK_EQ(inst.mem_store.manifest_write_count, writes_before);
                } else {
                    CHECK(ok);
                    if (is_dirty_opened && effective_choice == IDYES) {
                        ++inst.idyes_disk_writes;
                    }
                    if (was_dirty_temp) {
                        const auto it = inst.mem_store.files.find(core::temp_note_rel_path(id));
                        CHECK(it != inst.mem_store.files.end());
                        if (it != inst.mem_store.files.end()) {
                            CHECK_EQ(it->second, expected_temp_body);
                        }
                    }
                }
                break;
            }

            case 3: {  // redundant same-mode set_note_lock_mode (0 manifest writes)
                const std::size_t writes_before = inst.mem_store.manifest_write_count;
                CHECK(inst.coord->set_note_lock_mode(id, rec_before->lock_mode));
                CHECK_EQ(inst.mem_store.manifest_write_count, writes_before);
                break;
            }

            case 4: {  // set_note_display_alias (valid ASCII/CJK/emoji/clear)
                const std::string_view alias = kAliases[sub_val % kAliases.size()];
                const bool is_opened = (rec_before->kind == core::NoteKind::Opened);
                const std::size_t writes_before = inst.mem_store.manifest_write_count;
                const bool ok = inst.coord->set_note_display_alias(id, alias);
                if (!is_opened) {
                    CHECK(!ok);
                    CHECK_EQ(inst.mem_store.manifest_write_count, writes_before);
                } else {
                    CHECK(ok);
                }
                break;
            }

            case 5: {  // whitespace-padded unchanged & tab-rejected aliases (0 manifest writes)
                const std::size_t writes_before = inst.mem_store.manifest_write_count;
                const bool is_opened = (rec_before->kind == core::NoteKind::Opened);
                const std::string padded = "   " + rec_before->display_alias + "   ";
                const bool ok_pad = inst.coord->set_note_display_alias(id, padded);
                CHECK_EQ(ok_pad, is_opened);
                CHECK_EQ(inst.mem_store.manifest_write_count, writes_before);

                const bool ok_tab = inst.coord->set_note_display_alias(id, "bad\talias");
                CHECK(!ok_tab);
                CHECK_EQ(inst.mem_store.manifest_write_count, writes_before);
                break;
            }

            case 6: {  // Ctrl+E on MainWindow and peer PopOutWindow
                CHECK(inst.main_win->handle_shortcut('E', true, false));
                if (hit_popout_shortcut) {
                    ui::PopOutWindow* pop = inst.coord->find_popout(inst.popout_note_ids[pop_idx]);
                    if (pop != nullptr) {
                        CHECK(pop->handle_shortcut('E', true, false));
                    }
                }
                break;
            }

            case 7: {  // toggle_checkbox (ViewOnly vs ReadOnly; cap Opened disk writes <= 4/inst)
                const auto mark_off = find_first_checkbox_mark_offset(rec_before->body);
                if (!mark_off.has_value()) {
                    break;
                }
                const bool is_md = (inst.coord->store().effective_format(id).value_or(
                                        core::NoteFormat::PlainText) ==
                                    core::NoteFormat::Markdown);
                const bool is_opened_md_writable =
                    (rec_before->kind == core::NoteKind::Opened && is_md &&
                     rec_before->lock_mode != core::NoteLockMode::ReadOnly);
                if (is_opened_md_writable && inst.opened_checkbox_writes >= 4) {
                    break;
                }
                const std::string prev_body = rec_before->body;
                const std::uint64_t prev_rev = rec_before->content_revision;
                const core::CheckboxToggleResult res =
                    inst.coord->toggle_checkbox(id, prev_rev, *mark_off);
                const core::NoteRecord* after = inst.coord->store().find(id);
                REQUIRE(after != nullptr);
                if (rec_before->lock_mode == core::NoteLockMode::ReadOnly || !is_md) {
                    CHECK(!res.patched);
                    CHECK_EQ(after->body, prev_body);
                    CHECK_EQ(after->content_revision, prev_rev);
                } else {
                    CHECK(res.patched);
                    CHECK(after->body != prev_body);
                    if (is_opened_md_writable) {
                        ++inst.opened_checkbox_writes;
                    }
                }
                break;
            }

            default:
                break;
        }

        inst.check_lock_invariants(_ctx);
    };

    static constexpr std::array<int, 3> kChoices = {IDYES, IDNO, IDCANCEL};
    for (int step = 0; step < 400; ++step) {
        // Seed first 8 steps to exercise every op & CJK/emoji alias early before warmup snapshot.
        const std::uint32_t op = (step < 8) ? static_cast<std::uint32_t>(step) : (rng() % 8u);
        const std::size_t note_idx =
            (step < 8) ? static_cast<std::size_t>((step == 4) ? 4 : step) : (rng() % 8u);
        const std::uint32_t sub_val = (step == 4) ? 1u : rng();
        const int raw_choice = kChoices[rng() % kChoices.size()];
        const bool hit_pop = (rng() % 2u) == 0u;
        const std::size_t pop_idx = rng() % 4u;

        apply_step(*inst_a, step, op, note_idx, sub_val, raw_choice, hit_pop, pop_idx);
        apply_step(*inst_b, step, op, note_idx, sub_val, raw_choice, hit_pop, pop_idx);

        if (step == 99) {
            // Flush pending temp auto-save timers and clear Win32 caret focus after a 100-step
            // warmup wave so transient WM_TIMER/RICHEDIT50W caret slots don't skew delta checks.
            (void)inst_a->coord->flush_pending_temp_saves();
            (void)inst_b->coord->flush_pending_temp_saves();
            ::SetFocus(nullptr);
            baseline = capture_gui_resources();
        }
    }

    // Flush pending temp writes before handle delta & re-hydration parity checks so no transient
    // debounced WM_TIMER or RICHEDIT50W caret USER object remains armed from step 399.
    CHECK(inst_a->coord->flush_pending_temp_saves());
    CHECK(inst_b->coord->flush_pending_temp_saves());
    ::SetFocus(nullptr);

    const GuiResourceSnapshot after_soak = capture_gui_resources();
    CHECK(after_soak.gdi <= baseline.gdi);
    if (after_soak.user > baseline.user) {
        CHECK_EQ(after_soak.user, baseline.user);
    }

    // Live store parity & window caption parity across Instance A and Instance B.
    check_note_records_identical(_ctx, inst_a->coord->store().notes(),
                                 inst_b->coord->store().notes());
    const std::wstring main_cap_a = get_window_text_w(inst_a->main_win->hwnd());
    const std::wstring main_cap_b = get_window_text_w(inst_b->main_win->hwnd());
    CHECK(main_cap_a == main_cap_b);
    CHECK(main_cap_a ==
          expected_main_caption(inst_a->coord->store().find(inst_a->coord->active_note_id())));

    for (core::NoteId pid : inst_a->popout_note_ids) {
        const ui::PopOutWindow* pop_a = inst_a->coord->find_popout(pid);
        const ui::PopOutWindow* pop_b = inst_b->coord->find_popout(pid);
        REQUIRE(pop_a != nullptr);
        REQUIRE(pop_b != nullptr);
        const std::wstring cap_a = get_window_text_w(pop_a->hwnd());
        const std::wstring cap_b = get_window_text_w(pop_b->hwnd());
        CHECK(cap_a == cap_b);
        CHECK(cap_a == expected_popout_caption(inst_a->coord->store().find(pid)));
    }

    // Normalized session.ini bytes must be bit-identical.
    const auto man_a = inst_a->mem_store.manifest();
    const auto man_b = inst_b->mem_store.manifest();
    REQUIRE(man_a.has_value());
    REQUIRE(man_b.has_value());
    const std::string norm_a = normalize_manifest_root(*man_a, inst_a->root_utf8);
    const std::string norm_b = normalize_manifest_root(*man_b, inst_b->root_utf8);
    CHECK_EQ(norm_a, norm_b);

    // Re-hydrate each instance's session.ini into a fresh AppCoordinator and compare records.
    std::uint64_t tick_ra = 5000;
    std::uint64_t tick_rb = 5000;
    ui::AppCoordinator rehydrated_a(make_sandboxed_services(inst_a->mem_store, tick_ra));
    ui::AppCoordinator rehydrated_b(make_sandboxed_services(inst_b->mem_store, tick_rb));
    const core::SessionLoadResult load_a = rehydrated_a.load_and_hydrate_session();
    const core::SessionLoadResult load_b = rehydrated_b.load_and_hydrate_session();
    CHECK_EQ(load_a.status, core::SessionLoadStatus::Ok);
    CHECK_EQ(load_b.status, core::SessionLoadStatus::Ok);
    CHECK_EQ(rehydrated_a.store().notes().size(), std::size_t{8});
    check_note_records_identical(_ctx, rehydrated_a.store().notes(), rehydrated_b.store().notes());
}

TEST(Ux3_Scale, SaveAsReadOnlyGuardAcross65NotesAndCanonicalAliases_ZeroDiskOrTrackerDrift) {
    test_platform::ScopedTempDir temp_dir(L"Ux3SaveAs65");
    REQUIRE(temp_dir.valid());
    const std::wstring docs_dir = temp_dir.create_subdir(L"docs");
    const std::wstring sub_dir = temp_dir.create_subdir(L"docs\\sub");
    REQUIRE(!docs_dir.empty());
    REQUIRE(!sub_dir.empty());

    InMemorySessionStore mem_store;
    std::uint64_t tick = 2000;
    ui::AppCoordinator coord(make_sandboxed_services(mem_store, tick));

    core::SessionSnapshot snap{};
    snap.next_note_id = 65;
    snap.active_note_id = 1;

    // 16 Temp notes (IDs 1..16).
    for (int i = 0; i < 16; ++i) {
        core::NoteRecord temp{};
        temp.id = static_cast<core::NoteId>(i + 1);
        temp.kind = core::NoteKind::Temporary;
        temp.title = "Temp " + std::to_string(i);
        temp.body = "Temp body " + std::to_string(i) + "\r\n";
        snap.temp_notes.push_back(std::move(temp));
    }

    struct TrackedReadOnly {
        core::NoteId id = core::kInvalidNoteId;
        std::wstring filename;
        std::wstring wide_path;
        std::string utf8_path;
        std::string canonical_key;
        std::string original_bytes;
        bool missing = false;
    };

    std::vector<core::NoteId> source_ids;
    std::vector<TrackedReadOnly> ro_targets;
    ro_targets.reserve(17);

    auto make_opened_entry = [&](core::NoteId id, const std::wstring& filename,
                                 core::NoteLockMode lock_mode, bool create_on_disk,
                                 std::string_view content) -> TrackedReadOnly {
        const std::wstring full_w = docs_dir + L"\\" + filename;
        const auto full_u8 = platform::wide_to_utf8(full_w);
        CHECK(full_u8.has_value());
        if (!full_u8.has_value()) {
            return {};
        }
        if (create_on_disk) {
            const bool wrote = test_platform::write_file_bytes(full_w, content);
            CHECK(wrote);
            if (!wrote) {
                return {};
            }
        }
        snap.opened_notes.push_back(core::OpenedNoteEntry{id, *full_u8, "", lock_mode});
        TrackedReadOnly info{};
        info.id = id;
        info.filename = filename;
        info.wide_path = full_w;
        info.utf8_path = *full_u8;
        info.canonical_key = core::canonicalize_windows_path_key_utf8(*full_u8);
        info.original_bytes = std::string(content);
        info.missing = !create_on_disk;
        return info;
    };

    // 16 Unlocked Opened notes (IDs 17..32).
    for (int i = 0; i < 16; ++i) {
        const core::NoteId id = static_cast<core::NoteId>(17 + i);
        const std::wstring fname = L"unlocked_" + std::to_wstring(i) +
                                   ((i % 2 == 0) ? L".md" : L".txt");
        (void)make_opened_entry(id, fname, core::NoteLockMode::Unlocked, true,
                                "Unlocked content " + std::to_string(i) + "\r\n");
        source_ids.push_back(id);
    }

    // 16 ViewOnly Opened notes (IDs 33..48).
    for (int i = 0; i < 16; ++i) {
        const core::NoteId id = static_cast<core::NoteId>(33 + i);
        const std::wstring fname = L"viewonly_" + std::to_wstring(i) + L".md";
        (void)make_opened_entry(id, fname, core::NoteLockMode::ViewOnly, true,
                                "ViewOnly content " + std::to_string(i) + "\r\n");
        source_ids.push_back(id);
    }

    // 16 ReadOnly Opened notes (IDs 49..64), 4 absent on disk so sync.missing == true.
    for (int i = 0; i < 16; ++i) {
        const core::NoteId id = static_cast<core::NoteId>(49 + i);
        const bool is_missing = (i < 4);
        const std::wstring fname =
            (is_missing ? L"readonly_missing_" : L"readonly_") + std::to_wstring(i) + L".md";
        TrackedReadOnly ro = make_opened_entry(
            id, fname, core::NoteLockMode::ReadOnly, !is_missing,
            is_missing ? std::string() : ("ReadOnly original " + std::to_string(i) + "\r\n"));
        ro_targets.push_back(std::move(ro));
    }

    // Also include Temp notes as peer sources.
    for (int i = 0; i < 16; ++i) {
        source_ids.push_back(static_cast<core::NoteId>(i + 1));
    }

    coord.hydrate_session_notes(snap, nullptr, false);
    REQUIRE(coord.store().notes().size() == std::size_t{64});

    // Verify all 4 missing ReadOnly notes were hydrated with sync.missing == true.
    for (std::size_t i = 0; i < 4u; ++i) {
        const core::NoteRecord* rec = coord.store().find(ro_targets[i].id);
        REQUIRE(rec != nullptr);
        CHECK_EQ(rec->lock_mode, core::NoteLockMode::ReadOnly);
        CHECK(rec->sync.missing);
    }

    // Open note #65 and lock it to ReadOnly to cross the 64 -> 65 growth boundary.
    const std::wstring fname_65 = L"readonly_65.md";
    const std::wstring full_65_w = docs_dir + L"\\" + fname_65;
    const std::string body_65 = "ReadOnly note 65 original bytes\r\n";
    REQUIRE(test_platform::write_file_bytes(full_65_w, body_65));
    const ui::OpenFileOutcome open_65 = coord.open_file_from_wide_path(full_65_w);
    REQUIRE(open_65.status == ui::OpenFileStatus::Ok);
    REQUIRE(coord.set_note_lock_mode(open_65.note_id, core::NoteLockMode::ReadOnly));
    const auto full_65_u8 = platform::wide_to_utf8(full_65_w);
    REQUIRE(full_65_u8.has_value());
    ro_targets.push_back(TrackedReadOnly{
        open_65.note_id,
        fname_65,
        full_65_w,
        *full_65_u8,
        core::canonicalize_windows_path_key_utf8(*full_65_u8),
        body_65,
        false,
    });
    REQUIRE(coord.store().notes().size() == std::size_t{65});
    CHECK_EQ(ro_targets.size(), std::size_t{17});

    const auto docs_u8 = platform::wide_to_utf8(docs_dir);
    REQUIRE(docs_u8.has_value());

    const std::size_t manifest_writes_before = mem_store.manifest_write_count;
    const std::size_t tracker_size_before = coord.self_write_tracker().size();
    CHECK_EQ(tracker_size_before, std::size_t{0});

    std::mt19937 rng(0x65C0111Du);
    for (int attempt = 0; attempt < 128; ++attempt) {
        const TrackedReadOnly& target = ro_targets[rng() % ro_targets.size()];
        const bool self_overwrite = (attempt % 4 == 0);
        const core::NoteId src_id =
            self_overwrite ? target.id : source_ids[rng() % source_ids.size()];

        std::string dest_u8;
        switch (attempt % 4) {
            case 0:
                dest_u8 = target.utf8_path;
                break;
            case 1:
                dest_u8 = ascii_uppercase_copy(target.utf8_path);
                break;
            case 2:
                dest_u8 = slash_to_forward_copy(target.utf8_path);
                break;
            case 3: {
                const auto fname_u8 = platform::wide_to_utf8(target.filename);
                REQUIRE(fname_u8.has_value());
                dest_u8 = *docs_u8 + "\\sub\\..\\" + *fname_u8;
                break;
            }
            default:
                dest_u8 = target.utf8_path;
                break;
        }

        const ui::SaveAsOutcome res = coord.save_note_as(src_id, dest_u8);
        CHECK(!res.ok);
        CHECK(res.error.find("Read-Only") != std::string::npos);
        CHECK(!coord.self_write_tracker().should_suppress(
            target.canonical_key, std::nullopt, coord.current_time_ms()));
    }

    CHECK_EQ(mem_store.manifest_write_count, manifest_writes_before);
    CHECK_EQ(coord.self_write_tracker().size(), tracker_size_before);
    CHECK(coord.self_write_tracker().empty());
    CHECK_EQ(coord.store().notes().size(), std::size_t{65});

    // Verify all 13 surviving ReadOnly files are byte-identical and all 4 missing stay absent.
    int surviving_count = 0;
    int missing_count = 0;
    for (const TrackedReadOnly& ro : ro_targets) {
        if (ro.missing) {
            ++missing_count;
            CHECK_EQ(::GetFileAttributesW(ro.wide_path.c_str()),
                     static_cast<DWORD>(INVALID_FILE_ATTRIBUTES));
        } else {
            ++surviving_count;
            const auto disk_bytes = platform::read_file_bytes(ro.wide_path);
            REQUIRE(disk_bytes.has_value());
            CHECK_EQ(*disk_bytes, ro.original_bytes);
        }
    }
    CHECK_EQ(surviving_count, 13);
    CHECK_EQ(missing_count, 4);

    // 4 legitimate exports FROM surviving ReadOnly notes to fresh non-colliding paths.
    static constexpr std::array<std::size_t, 4> kExportIndices = {4u, 8u, 12u, 16u};
    for (std::size_t i = 0; i < kExportIndices.size(); ++i) {
        const TrackedReadOnly& ro = ro_targets[kExportIndices[i]];
        REQUIRE(!ro.missing);
        const std::wstring export_w =
            docs_dir + L"\\export_from_ro_" + std::to_wstring(i) + L".md";
        const auto export_u8 = platform::wide_to_utf8(export_w);
        REQUIRE(export_u8.has_value());

        const ui::SaveAsOutcome exp_res = coord.save_note_as(ro.id, *export_u8);
        CHECK(exp_res.ok);

        const auto exported_bytes = platform::read_file_bytes(export_w);
        REQUIRE(exported_bytes.has_value());
        CHECK_EQ(*exported_bytes, ro.original_bytes);

        const auto orig_bytes = platform::read_file_bytes(ro.wide_path);
        REQUIRE(orig_bytes.has_value());
        CHECK_EQ(*orig_bytes, ro.original_bytes);
    }
}

TEST(Ux3_Scale, HeaderLockBadgeAndSplitTitleGeometrySweep_NoOverlapMonotonicAndOrderIndependent) {
    test_platform::ScopedTempDir temp_dir(L"Ux3Geom");
    REQUIRE(temp_dir.valid());

    InMemorySessionStore mem_store;
    std::uint64_t tick = 3000;
    ui::AppCoordinator coord(make_sandboxed_services(mem_store, tick));
    REQUIRE(coord.init_graphics());
    (void)coord.load_and_hydrate_session();

    const std::wstring md_path = temp_dir.path() + L"\\geom_note.md";
    const std::wstring txt_path = temp_dir.path() + L"\\geom_note.txt";
    REQUIRE(test_platform::write_file_bytes(md_path, "# Heading\r\nParagraph text\r\n"));
    REQUIRE(test_platform::write_file_bytes(txt_path, "Plain text note\r\n"));
    const ui::OpenFileOutcome open_md = coord.open_file_from_wide_path(md_path);
    const ui::OpenFileOutcome open_txt = coord.open_file_from_wide_path(txt_path);
    REQUIRE(open_md.status == ui::OpenFileStatus::Ok);
    REQUIRE(open_txt.status == ui::OpenFileStatus::Ok);

    ui::MainWindow main_win(coord);
    REQUIRE(main_win.create(::GetModuleHandleW(nullptr), 0, false));
    ui::PopOutWindow* popout = coord.open_or_focus_popout(open_md.note_id, nullptr, false);
    REQUIRE(popout != nullptr);

    // Local sweep store with empty bodies so update_layout probes pure header geometry swiftly.
    core::NoteStore sweep_store;
    std::vector<core::NoteRecord> sweep_notes;
    static constexpr std::array<core::NoteLockMode, 3> kLockModes = {
        core::NoteLockMode::Unlocked,
        core::NoteLockMode::ViewOnly,
        core::NoteLockMode::ReadOnly,
    };
    std::array<std::array<core::NoteId, 3>, 2> sweep_ids{};
    for (int f = 0; f < 2; ++f) {
        const std::string ext = (f == 0) ? ".md" : ".txt";
        for (int l = 0; l < 3; ++l) {
            const core::NoteId id = static_cast<core::NoteId>(f * 3 + l + 1);
            core::NoteRecord rec{};
            rec.id = id;
            rec.kind = core::NoteKind::Opened;
            rec.title = "sweep_" + std::to_string(id) + ext;
            rec.display_path = "C:\\Sweep\\" + rec.title;
            rec.canonical_key = core::canonicalize_windows_path_key_utf8(rec.display_path);
            rec.body.clear();
            rec.lock_mode = kLockModes[static_cast<std::size_t>(l)];
            sweep_ids[static_cast<std::size_t>(f)][static_cast<std::size_t>(l)] = id;
            sweep_notes.push_back(std::move(rec));
        }
    }
    sweep_store.restore_session(10, std::move(sweep_notes));

    static constexpr std::array<float, 8> kDpiScales = {
        1.0f, 1.25f, 1.5f, 1.75f, 2.0f, 2.25f, 2.5f, 2.75f,
    };
    std::vector<float> widths;
    // Start at 84 DIP where all 3 header icon buttons fit without collision; narrow 24..76 DIP
    // button overlap/inversion is isolated in BUG-005 repro test below.
    for (int w = 84; w <= 220; w += 4) {
        widths.push_back(static_cast<float>(w));
    }

    const std::size_t total_tuples = kDpiScales.size() * widths.size() * 2u * 2u * 3u;
    std::vector<HeaderRectTuple> forward_results(total_tuples);

    auto run_tuple = [&](std::size_t di, std::size_t wi, std::size_t fi, std::size_t ki,
                         std::size_t li) -> HeaderRectTuple {
        const float dpi = kDpiScales[di];
        const float width_dip = widths[wi];
        const bool is_main = (ki == 0u);
        const core::NoteId id = sweep_ids[fi][li];
        ui::NotePaneView& pane = is_main ? main_win.note_pane() : popout->note_pane();

        pane.bind_note(sweep_store, id);
        const core::RectDip mid_dip{0.0f, 0.0f, width_dip, 120.0f};
        (void)pane.update_layout(sweep_store, mid_dip, core::RectDip{}, false, dpi, nullptr);

        return HeaderRectTuple{
            pane.left_panel_button_rect_px(),
            pane.lock_badge_rect_px(),
            pane.mode_button_rect_px(),
            pane.chapters_button_rect_px(),
        };
    };

    auto encode_index = [&](std::size_t di, std::size_t wi, std::size_t fi, std::size_t ki,
                            std::size_t li) -> std::size_t {
        return (((di * widths.size() + wi) * 2u + fi) * 2u + ki) * 3u + li;
    };

    // Forward sweep + invariant checks + monotonicity of lock_badge visibility across width.
    for (std::size_t di = 0; di < kDpiScales.size(); ++di) {
        const float dpi = kDpiScales[di];
        for (std::size_t fi = 0; fi < 2u; ++fi) {
            for (std::size_t ki = 0; ki < 2u; ++ki) {
                for (std::size_t li = 0; li < 3u; ++li) {
                    const core::NoteLockMode lock_mode = kLockModes[li];
                    bool badge_ever_visible = false;
                    for (std::size_t wi = 0; wi < widths.size(); ++wi) {
                        const core::RectDip mid_dip{0.0f, 0.0f, widths[wi], 120.0f};
                        const RECT mid_px = ui::to_win_rect(mid_dip, dpi);
                        const HeaderRectTuple t = run_tuple(di, wi, fi, ki, li);
                        forward_results[encode_index(di, wi, fi, ki, li)] = t;

                        if (lock_mode != core::NoteLockMode::Unlocked) {
                            CHECK(is_empty_rect(t.mode_btn));
                        }

                        const std::array<RECT, 4> rects = {
                            t.left_btn, t.lock_badge, t.mode_btn, t.chapters_btn};
                        std::vector<RECT> non_empty;
                        for (const RECT& r : rects) {
                            if (r.left == 0 && r.top == 0 && r.right == 0 && r.bottom == 0) {
                                continue;
                            }
                            CHECK(is_nonempty_ordered_rect(r));
                            CHECK(rect_inside(r, mid_px));
                            non_empty.push_back(r);
                        }
                        for (std::size_t a = 0; a < non_empty.size(); ++a) {
                            for (std::size_t b = a + 1u; b < non_empty.size(); ++b) {
                                CHECK(!rects_overlap(non_empty[a], non_empty[b]));
                            }
                        }

                        const bool badge_visible = is_nonempty_ordered_rect(t.lock_badge);
                        if (badge_ever_visible) {
                            CHECK(badge_visible);
                        }
                        if (badge_visible) {
                            badge_ever_visible = true;
                        }
                    }
                }
            }
        }
    }

    // Reverse sweep must yield bit-identical RECTs for every tuple.
    for (std::size_t di = kDpiScales.size(); di-- > 0;) {
        for (std::size_t wi = widths.size(); wi-- > 0;) {
            for (std::size_t fi = 2u; fi-- > 0;) {
                for (std::size_t ki = 2u; ki-- > 0;) {
                    for (std::size_t li = 3u; li-- > 0;) {
                        const HeaderRectTuple rev = run_tuple(di, wi, fi, ki, li);
                        const HeaderRectTuple& fwd =
                            forward_results[encode_index(di, wi, fi, ki, li)];
                        CHECK(tuple_equal(rev, fwd));
                    }
                }
            }
        }
    }

    // Paint pass 1: Split-title note with 512-char mixed ASCII/CJK/emoji alias, long filename,
    // ReadOnly, sync.dirty = true, sync.missing = true across 3 narrow widths around suffix reserve.
    const std::wstring long_split_name =
        L"very_long_split_title_note_for_narrow_header_truncation_testing_0123456789.md";
    const std::wstring long_split_path = temp_dir.path() + L"\\" + long_split_name;
    REQUIRE(test_platform::write_file_bytes(long_split_path, "# Split\r\nContent\r\n"));
    const ui::OpenFileOutcome open_split = coord.open_file_from_wide_path(long_split_path);
    REQUIRE(open_split.status == ui::OpenFileStatus::Ok);
    const std::string long_alias = make_mixed_alias_512_codepoints();
    CHECK(coord.set_note_display_alias(open_split.note_id, long_alias));
    CHECK(coord.set_note_lock_mode(open_split.note_id, core::NoteLockMode::ReadOnly));
    CHECK(coord.store().set_sync_flags(open_split.note_id, core::SyncFlags{true, true, false}));

    auto dc_rt = ui::create_dc_render_target(coord.d2d_factory());
    REQUIRE(static_cast<bool>(dc_rt));
    OffscreenDib narrow_dib(256, 160);
    REQUIRE(narrow_dib.valid());
    main_win.note_pane().bind_note(coord.store(), open_split.note_id);
    for (float narrow_w : {112.0f, 156.0f, 216.0f}) {
        (void)main_win.note_pane().update_layout(
            coord.store(), core::RectDip{0.0f, 0.0f, narrow_w, 160.0f}, core::RectDip{}, false,
            1.0f, nullptr);
        const HRESULT hr = main_win.note_pane().paint(narrow_dib.dc(), dc_rt.get(), coord.store());
        CHECK(SUCCEEDED(hr));
        ::GdiFlush();
        const RECT badge = main_win.note_pane().lock_badge_rect_px();
        CHECK(is_empty_rect(main_win.note_pane().mode_button_rect_px()));
        CHECK(is_nonempty_ordered_rect(badge));
        CHECK(narrow_dib.has_color_in_rect(badge, kReadOnlyLockInk));
    }

    // Paint pass 2: MainWindow with 65 mixed Temp/Opened locked+aliased rows (top + scrolled).
    std::vector<core::NoteId> temp_ids;
    std::vector<core::NoteId> opened_ids;
    for (const core::NoteRecord& r : coord.store().notes()) {
        if (r.kind == core::NoteKind::Temporary) {
            temp_ids.push_back(r.id);
        } else {
            opened_ids.push_back(r.id);
        }
    }
    while (temp_ids.size() < 8u) {
        const core::NoteId tid = coord.create_temporary_note();
        REQUIRE(tid != core::kInvalidNoteId);
        (void)coord.edit_note_body(tid, "Temp body\r\n");
        temp_ids.push_back(tid);
    }
    for (std::size_t i = 0; i < temp_ids.size(); ++i) {
        const core::NoteLockMode mode = kLockModes[i % 3u];
        CHECK(coord.set_note_lock_mode(temp_ids[i], mode));
    }
    while (temp_ids.size() + opened_ids.size() < 65u) {
        const std::size_t idx = opened_ids.size();
        const std::wstring opath =
            temp_dir.path() + L"\\row_" + std::to_wstring(idx) +
            ((idx % 2u == 0u) ? L".md" : L".txt");
        REQUIRE(test_platform::write_file_bytes(opath, "Row body\r\n"));
        const ui::OpenFileOutcome o = coord.open_file_from_wide_path(opath);
        REQUIRE(o.status == ui::OpenFileStatus::Ok);
        opened_ids.push_back(o.note_id);
    }
    for (std::size_t i = 0; i < opened_ids.size(); ++i) {
        const core::NoteLockMode mode = kLockModes[i % 3u];
        CHECK(coord.set_note_lock_mode(opened_ids[i], mode));
        if (i % 2u == 0u) {
            CHECK(coord.set_note_display_alias(opened_ids[i], "Alias #" + std::to_string(i)));
        }
    }
    REQUIRE(coord.store().notes().size() == std::size_t{65});

    const float win_scale = ui::get_window_dpi_scale(main_win.hwnd());
    const int win_w = ui::dip_to_px(960.0f, win_scale);
    const int win_h = ui::dip_to_px(640.0f, win_scale);
    ::SetWindowPos(main_win.hwnd(), nullptr, 0, 0, win_w, win_h,
                   SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);

    // Pick a ReadOnly Temp row for top-view selection (index 2 => 2 % 3 == ReadOnly).
    const core::NoteId sel_top_id = temp_ids[2];
    main_win.select_note(sel_top_id);

    RECT cr{};
    REQUIRE(::GetClientRect(main_win.hwnd(), &cr) != FALSE);
    OffscreenDib win_dib(static_cast<int>(cr.right - cr.left),
                         static_cast<int>(cr.bottom - cr.top));
    REQUIRE(win_dib.valid());

    // Warmup paint before snapshotting GDI handle baseline.
    main_win.paint_to_dc(win_dib.dc());
    ::GdiFlush();
    const GuiResourceSnapshot paint_baseline = capture_gui_resources();

    const RECT list_rc = main_win.left_list_rect_px();
    REQUIRE(is_nonempty_ordered_rect(list_rc));
    const int sec_h = std::max(18, ui::dip_to_px(24.0f, win_scale));
    const int row_h = std::max(18, ui::dip_to_px(22.0f, win_scale));
    const int pad_x = ui::dip_to_px(6.0f, win_scale);
    const int icon_sz = std::max(10, ui::dip_to_px(10.0f, win_scale));

    auto make_row_rect = [&](int row_top) -> RECT {
        return RECT{list_rc.left, row_top, list_rc.right, row_top + row_h};
    };
    auto make_icon_rect = [&](const RECT& rrc) -> RECT {
        const int icon_y = rrc.top + (row_h - icon_sz) / 2;
        const int icon_right = rrc.right - pad_x;
        return RECT{icon_right - icon_sz, icon_y, icon_right, icon_y + icon_sz};
    };

    // Verify top view: selected ReadOnly Temp row draws white padlock ink; unselected ViewOnly &
    // ReadOnly rows draw RGB(10, 36, 106) and RGB(128, 0, 0).
    main_win.paint_to_dc(win_dib.dc());
    ::GdiFlush();
    int top_view_checked = 0;
    int top_read_checked = 0;
    bool top_sel_checked = false;
    for (std::size_t i = 0; i < temp_ids.size(); ++i) {
        const RECT rrc = make_row_rect(static_cast<int>(list_rc.top) + sec_h +
                                       static_cast<int>(i) * row_h);
        if (rrc.top < list_rc.top || rrc.bottom > list_rc.bottom) {
            continue;
        }
        const core::NoteRecord* rec = coord.store().find(temp_ids[i]);
        REQUIRE(rec != nullptr);
        if (rec->lock_mode == core::NoteLockMode::Unlocked) {
            continue;
        }
        const RECT icon_rc = make_icon_rect(rrc);
        if (rec->id == sel_top_id) {
            CHECK_EQ(win_dib.pixel_at(rrc.left + 2, rrc.top + 2), kViewOnlyLockInk);
            CHECK(win_dib.check_lock_glyph_pixels(icon_rc, rec->lock_mode, win_scale,
                                                  kSelectedRowInk, true, true));
            CHECK(!win_dib.has_color_in_rect(rrc, kReadOnlyLockInk));
            top_sel_checked = true;
        } else if (rec->lock_mode == core::NoteLockMode::ViewOnly) {
            CHECK(win_dib.check_lock_glyph_pixels(icon_rc, rec->lock_mode, win_scale,
                                                  kViewOnlyLockInk, false, true));
            ++top_view_checked;
        } else if (rec->lock_mode == core::NoteLockMode::ReadOnly) {
            CHECK(win_dib.check_lock_glyph_pixels(icon_rc, rec->lock_mode, win_scale,
                                                  kReadOnlyLockInk, true, false));
            ++top_read_checked;
        }
    }
    CHECK(top_sel_checked);
    CHECK(top_view_checked > 0);
    CHECK(top_read_checked > 0);

    // Scroll down via WM_MOUSEWHEEL at left_list_rect_px() center into Opened rows.
    const int scroll_notches = 10;
    const int step_px = ui::dip_to_px(36.0f, win_scale);
    const std::int64_t total_list_h =
        static_cast<std::int64_t>(sec_h) * 2 +
        static_cast<std::int64_t>(temp_ids.size() + opened_ids.size()) *
            static_cast<std::int64_t>(row_h);
    const int list_h = static_cast<int>(list_rc.bottom - list_rc.top);
    const int max_scroll = std::max(
        0, static_cast<int>(total_list_h - static_cast<std::int64_t>(list_h)));
    const int expected_scroll = std::clamp(scroll_notches * step_px, 0, max_scroll);
    REQUIRE(expected_scroll > 0);

    POINT wheel_pt{(list_rc.left + list_rc.right) / 2, (list_rc.top + list_rc.bottom) / 2};
    ::ClientToScreen(main_win.hwnd(), &wheel_pt);
    ::SendMessageW(main_win.hwnd(), WM_MOUSEWHEEL,
                   MAKEWPARAM(0, static_cast<short>(-WHEEL_DELTA * scroll_notches)),
                   MAKELPARAM(wheel_pt.x, wheel_pt.y));

    // Find first fully visible ViewOnly Opened row and select it.
    const int opened_start_y = static_cast<int>(list_rc.top) - expected_scroll + sec_h * 2 +
                               static_cast<int>(temp_ids.size()) * row_h;
    core::NoteId sel_scroll_id = core::kInvalidNoteId;
    for (std::size_t i = 0; i < opened_ids.size(); ++i) {
        const RECT rrc = make_row_rect(opened_start_y + static_cast<int>(i) * row_h);
        if (rrc.top < list_rc.top || rrc.bottom > list_rc.bottom) {
            continue;
        }
        const core::NoteRecord* rec = coord.store().find(opened_ids[i]);
        if (rec != nullptr && rec->lock_mode == core::NoteLockMode::ViewOnly) {
            sel_scroll_id = rec->id;
            break;
        }
    }
    REQUIRE(sel_scroll_id != core::kInvalidNoteId);
    main_win.select_note(sel_scroll_id);

    // Paint scrolled view repeatedly to ensure GDI objects remain bounded.
    for (int p = 0; p < 6; ++p) {
        main_win.paint_to_dc(win_dib.dc());
    }
    ::GdiFlush();

    int scroll_view_checked = 0;
    int scroll_read_checked = 0;
    bool scroll_sel_checked = false;
    for (std::size_t i = 0; i < opened_ids.size(); ++i) {
        const RECT rrc = make_row_rect(opened_start_y + static_cast<int>(i) * row_h);
        if (rrc.top < list_rc.top || rrc.bottom > list_rc.bottom) {
            continue;
        }
        const core::NoteRecord* rec = coord.store().find(opened_ids[i]);
        REQUIRE(rec != nullptr);
        if (rec->lock_mode == core::NoteLockMode::Unlocked) {
            continue;
        }
        const RECT icon_rc = make_icon_rect(rrc);
        if (rec->id == sel_scroll_id) {
            CHECK_EQ(win_dib.pixel_at(rrc.left + 2, rrc.top + 2), kViewOnlyLockInk);
            CHECK(win_dib.check_lock_glyph_pixels(icon_rc, rec->lock_mode, win_scale,
                                                  kSelectedRowInk, true, true));
            CHECK(!win_dib.has_color_in_rect(rrc, kReadOnlyLockInk));
            scroll_sel_checked = true;
        } else if (rec->lock_mode == core::NoteLockMode::ViewOnly) {
            CHECK(win_dib.check_lock_glyph_pixels(icon_rc, rec->lock_mode, win_scale,
                                                  kViewOnlyLockInk, false, true));
            ++scroll_view_checked;
        } else if (rec->lock_mode == core::NoteLockMode::ReadOnly) {
            CHECK(win_dib.check_lock_glyph_pixels(icon_rc, rec->lock_mode, win_scale,
                                                  kReadOnlyLockInk, true, false));
            ++scroll_read_checked;
        }
    }
    CHECK(scroll_sel_checked);
    CHECK(scroll_view_checked > 0);
    CHECK(scroll_read_checked > 0);

    const GuiResourceSnapshot paint_after = capture_gui_resources();
    CHECK(paint_after.gdi <= paint_baseline.gdi);
}

TEST(Ux3_Scale, InlineDisplayNameChurn128CyclesWithLockAndCollapseAutoCommit_ZeroHandleLeak) {
    test_platform::ScopedTempDir temp_dir(L"Ux3Inline");
    REQUIRE(temp_dir.valid());

    InMemorySessionStore mem_store;
    std::uint64_t tick = 4000;
    ui::AppCoordinator coord(make_sandboxed_services(mem_store, tick));
    REQUIRE(coord.init_graphics());
    (void)coord.load_and_hydrate_session();

    std::vector<core::NoteId> opened_ids;
    opened_ids.reserve(8);
    for (int i = 0; i < 8; ++i) {
        const std::wstring fpath = temp_dir.path() + L"\\inline_" + std::to_wstring(i) + L".md";
        REQUIRE(test_platform::write_file_bytes(fpath, "Inline note " + std::to_string(i) + "\r\n"));
        const ui::OpenFileOutcome out = coord.open_file_from_wide_path(fpath);
        REQUIRE(out.status == ui::OpenFileStatus::Ok);
        opened_ids.push_back(out.note_id);
    }

    ui::MainWindow main_win(coord);
    REQUIRE(main_win.create(::GetModuleHandleW(nullptr), 0, false));
    main_win.set_dialog_hooks(ui::MainWindowDialogHooks{});  // Real subclassed Win32 EDIT.

    const float win_scale = ui::get_window_dpi_scale(main_win.hwnd());
    ::SetWindowPos(main_win.hwnd(), nullptr, 0, 0, ui::dip_to_px(960.0f, win_scale),
                   ui::dip_to_px(640.0f, win_scale),
                   SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    main_win.select_note(opened_ids[0]);
    REQUIRE(!main_win.is_left_panel_collapsed());

    ui::PopOutWindow* popout = coord.open_or_focus_popout(opened_ids[0], nullptr, false);
    REQUIRE(popout != nullptr);

    static constexpr std::array<core::NoteLockMode, 3> kLockModes = {
        core::NoteLockMode::Unlocked,
        core::NoteLockMode::ViewOnly,
        core::NoteLockMode::ReadOnly,
    };

    std::mt19937 rng(0xA11A5128u);
    GuiResourceSnapshot baseline{};

    auto make_long_unicode_alias = [](int cycle) -> std::wstring {
        return L"Alias_\u7B14\u8BB0_\U0001F4CC_" + std::to_wstring(cycle) + L"_" +
               std::wstring(64, L'A' + static_cast<wchar_t>(cycle % 26));
    };

    for (int cycle = 0; cycle < 16 + 128; ++cycle) {
        const core::NoteId target_id =
            ((rng() % 2u) == 0u) ? opened_ids[0] : opened_ids[rng() % opened_ids.size()];
        const core::NoteRecord* before_rec = coord.store().find(target_id);
        REQUIRE(before_rec != nullptr);
        const std::string before_alias = before_rec->display_alias;
        const std::size_t writes_before = mem_store.manifest_write_count;

        switch (cycle % 8) {
            case 0: {  // VK_RETURN commit with Unicode/long alias
                const std::wstring alias_w = make_long_unicode_alias(cycle);
                const auto alias_u8 = platform::wide_to_utf8(alias_w);
                REQUIRE(alias_u8.has_value());
                main_win.action_set_display_name(target_id);
                HWND edit = main_win.rename_edit_hwnd();
                REQUIRE(edit != nullptr);
                CHECK_EQ(main_win.renaming_note_id(), target_id);
                ::SetWindowTextW(edit, alias_w.c_str());
                ::SendMessageW(edit, WM_KEYDOWN, VK_RETURN, 0);

                const core::NoteRecord* after_rec = coord.store().find(target_id);
                REQUIRE(after_rec != nullptr);
                CHECK_EQ(after_rec->display_alias, *alias_u8);
                break;
            }

            case 1: {  // VK_ESCAPE cancel (0 manifest writes)
                main_win.action_set_display_name(target_id);
                HWND edit = main_win.rename_edit_hwnd();
                REQUIRE(edit != nullptr);
                ::SetWindowTextW(edit, L"ShouldBeCancelledByEscape");
                ::SendMessageW(edit, WM_KEYDOWN, VK_ESCAPE, 0);

                const core::NoteRecord* after_rec = coord.store().find(target_id);
                REQUIRE(after_rec != nullptr);
                CHECK_EQ(after_rec->display_alias, before_alias);
                CHECK_EQ(mem_store.manifest_write_count, writes_before);
                break;
            }

            case 2: {  // "" empty clear
                main_win.action_set_display_name(target_id);
                HWND edit = main_win.rename_edit_hwnd();
                REQUIRE(edit != nullptr);
                ::SetWindowTextW(edit, L"");
                ::SendMessageW(edit, WM_KEYDOWN, VK_RETURN, 0);

                const core::NoteRecord* after_rec = coord.store().find(target_id);
                REQUIRE(after_rec != nullptr);
                CHECK(after_rec->display_alias.empty());
                break;
            }

            case 3: {  // BOM + spaces clear (L"\xFEFF   \xFEFF")
                main_win.action_set_display_name(target_id);
                HWND edit = main_win.rename_edit_hwnd();
                REQUIRE(edit != nullptr);
                ::SetWindowTextW(edit, L"\xFEFF   \xFEFF");
                ::SendMessageW(edit, WM_KEYDOWN, VK_RETURN, 0);

                const core::NoteRecord* after_rec = coord.store().find(target_id);
                REQUIRE(after_rec != nullptr);
                CHECK(after_rec->display_alias.empty());
                break;
            }

            case 4: {  // unchanged alias commit (0 manifest writes)
                main_win.action_set_display_name(target_id);
                HWND edit = main_win.rename_edit_hwnd();
                REQUIRE(edit != nullptr);
                ::SendMessageW(edit, WM_KEYDOWN, VK_RETURN, 0);

                const core::NoteRecord* after_rec = coord.store().find(target_id);
                REQUIRE(after_rec != nullptr);
                CHECK_EQ(after_rec->display_alias, before_alias);
                CHECK_EQ(mem_store.manifest_write_count, writes_before);
                break;
            }

            case 5: {  // L"bad\talias" tab control-char rejected (0 manifest writes)
                main_win.action_set_display_name(target_id);
                HWND edit = main_win.rename_edit_hwnd();
                REQUIRE(edit != nullptr);
                ::SetWindowTextW(edit, L"bad\talias");
                ::SendMessageW(edit, WM_KEYDOWN, VK_RETURN, 0);

                const core::NoteRecord* after_rec = coord.store().find(target_id);
                REQUIRE(after_rec != nullptr);
                CHECK_EQ(after_rec->display_alias, before_alias);
                CHECK_EQ(mem_store.manifest_write_count, writes_before);
                break;
            }

            case 6: {  // action_set_note_lock_mode auto-commit mid-edit
                const std::wstring committed_w = L"LockCommit_" + std::to_wstring(cycle);
                const auto committed_u8 = platform::wide_to_utf8(committed_w);
                REQUIRE(committed_u8.has_value());
                const core::NoteLockMode next_lock =
                    kLockModes[(static_cast<std::size_t>(before_rec->lock_mode) + 1u) % 3u];
                main_win.action_set_display_name(target_id);
                HWND edit = main_win.rename_edit_hwnd();
                REQUIRE(edit != nullptr);
                ::SetWindowTextW(edit, committed_w.c_str());
                CHECK(main_win.action_set_note_lock_mode(target_id, next_lock));

                const core::NoteRecord* after_rec = coord.store().find(target_id);
                REQUIRE(after_rec != nullptr);
                CHECK_EQ(after_rec->display_alias, *committed_u8);
                CHECK_EQ(after_rec->lock_mode, next_lock);
                break;
            }

            case 7: {  // toggle_left_panel() auto-commit mid-edit, then immediately restore
                const std::wstring committed_w = L"CollapseCommit_" + std::to_wstring(cycle);
                const auto committed_u8 = platform::wide_to_utf8(committed_w);
                REQUIRE(committed_u8.has_value());
                main_win.action_set_display_name(target_id);
                HWND edit = main_win.rename_edit_hwnd();
                REQUIRE(edit != nullptr);
                ::SetWindowTextW(edit, committed_w.c_str());
                main_win.toggle_left_panel();
                CHECK(main_win.is_left_panel_collapsed());

                const core::NoteRecord* after_rec = coord.store().find(target_id);
                REQUIRE(after_rec != nullptr);
                CHECK_EQ(after_rec->display_alias, *committed_u8);

                // Restore left panel immediately for subsequent inline edits.
                main_win.toggle_left_panel();
                CHECK(!main_win.is_left_panel_collapsed());
                break;
            }

            default:
                break;
        }

        CHECK(main_win.rename_edit_hwnd() == nullptr);
        CHECK_EQ(main_win.renaming_note_id(), core::kInvalidNoteId);

        const core::NoteRecord* active_rec = coord.store().find(coord.active_note_id());
        const core::NoteRecord* note0_rec = coord.store().find(opened_ids[0]);
        REQUIRE(active_rec != nullptr);
        REQUIRE(note0_rec != nullptr);
        CHECK(get_window_text_w(main_win.hwnd()) == expected_main_caption(active_rec));
        CHECK(get_window_text_w(popout->hwnd()) == expected_popout_caption(note0_rec));

        if (cycle == 15) {
            baseline = capture_gui_resources();
        }
    }

    const GuiResourceSnapshot after_churn = capture_gui_resources();
    CHECK(after_churn.gdi <= baseline.gdi);
    CHECK(after_churn.user <= baseline.user);
}

TEST(Ux3_Scale, HeaderIconButtons_NarrowWidthDoesNotInvertOrOverlap) {
    test_platform::ScopedTempDir temp(L"Ux3NarrowHdr");
    REQUIRE(temp.valid());
    const std::wstring docs_dir = temp.create_subdir(L"docs");
    REQUIRE(!docs_dir.empty());

    InMemorySessionStore mem_store;
    std::uint64_t fake_clock = 1000;
    ui::AppCoordinator coord(make_sandboxed_services(mem_store, fake_clock));
    REQUIRE(coord.init_graphics());

    const std::wstring md_w = docs_dir + L"\\narrow.md";
    REQUIRE(test_platform::write_file_bytes(md_w, "# Narrow\r\n"));
    const ui::OpenFileOutcome open_res = coord.open_file_from_wide_path(md_w);
    REQUIRE(open_res.status == ui::OpenFileStatus::Ok);

    ui::MainWindow main_win(coord);
    REQUIRE(main_win.create(::GetModuleHandleW(nullptr), 0, false, SW_HIDE));
    main_win.select_note(open_res.note_id);

    for (int w = 24; w <= 76; w += 4) {
        const core::RectDip mid_dip{0.0f, 0.0f, static_cast<float>(w), 120.0f};
        const RECT mid_px = ui::to_win_rect(mid_dip, 1.0f);
        (void)main_win.note_pane().update_layout(coord.store(), mid_dip, core::RectDip{}, false,
                                                 1.0f, nullptr);

        const std::array<RECT, 4> rects = {
            main_win.note_pane().left_panel_button_rect_px(),
            main_win.note_pane().lock_badge_rect_px(),
            main_win.note_pane().mode_button_rect_px(),
            main_win.note_pane().chapters_button_rect_px(),
        };
        std::vector<RECT> non_empty;
        for (const RECT& r : rects) {
            if (r.left == 0 && r.top == 0 && r.right == 0 && r.bottom == 0) {
                continue;
            }
            CHECK(is_nonempty_ordered_rect(r));
            CHECK(rect_inside(r, mid_px));
            non_empty.push_back(r);
        }
        for (std::size_t a = 0; a < non_empty.size(); ++a) {
            for (std::size_t b = a + 1u; b < non_empty.size(); ++b) {
                CHECK(!rects_overlap(non_empty[a], non_empty[b]));
            }
        }
    }
}
