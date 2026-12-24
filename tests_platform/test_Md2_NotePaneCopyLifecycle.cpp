#include "TestFramework.hpp"
#include "PlatformTestHelpers.hpp"

#include "core/LayoutModel.hpp"
#include "core/MarkdownParser.hpp"
#include "core/NoteStore.hpp"
#include "core/NoteTypes.hpp"
#include "platform/Win32Handles.hpp"
#include "ui/FontLoader.hpp"
#include "ui/MarkdownRenderer.hpp"
#include "ui/NotePaneView.hpp"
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

#include <algorithm>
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

using pin_notes::core::NoteEvent;
using pin_notes::core::NoteId;
using pin_notes::core::NoteStore;
using pin_notes::core::OpenNoteResult;
using pin_notes::core::RectDip;
using pin_notes::core::SaveAsCommitResult;
using pin_notes::core::SubscriptionId;
using pin_notes::core::kInvalidNoteId;
using pin_notes::core::kInvalidSubscriptionId;
using pin_notes::platform::UniqueGdiObject;
using pin_notes::platform::UniqueMemoryDc;
using pin_notes::test_platform::ScopedHiddenWindow;
using pin_notes::test_platform::create_d2d_factory;
using pin_notes::test_platform::create_dwrite_factory;
using pin_notes::ui::CodeCopyHitTarget;
using pin_notes::ui::FontLoader;
using pin_notes::ui::LaidOutBlock;
using pin_notes::ui::NotePaneCallbacks;
using pin_notes::ui::NotePaneTooltipHit;
using pin_notes::ui::NotePaneView;
using pin_notes::ui::ViewLayout;
using pin_notes::ui::create_dc_render_target;
using pin_notes::ui::default_win98_theme;

constexpr int kViewLeftPx = 2;
constexpr int kViewTopPx = 30;
constexpr int kPanelWidth540ScrollbarLeftPx = 522;
constexpr float kPanelChromeHeightDip = 32.0f;

struct OffscreenBgraCanvas {
    int width = 0;
    int height = 0;
    UniqueMemoryDc dc{};
    UniqueGdiObject<HBITMAP> dib{};
    HGDIOBJ old_bmp = nullptr;

    OffscreenBgraCanvas(int w, int h) noexcept : width(w), height(h) {
        if (w <= 0 || h <= 0) {
            return;
        }
        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = w;
        bmi.bmiHeader.biHeight = -h;
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;

        void* bits = nullptr;
        dib.reset(::CreateDIBSection(nullptr, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0));
        if (!dib || bits == nullptr) {
            dib.reset();
            return;
        }
        dc.reset(::CreateCompatibleDC(nullptr));
        if (!dc) {
            dib.reset();
            return;
        }
        const HGDIOBJ prev = ::SelectObject(dc.get(), dib.get());
        if (prev == nullptr || prev == HGDI_ERROR) {
            dc.reset();
            dib.reset();
            return;
        }
        old_bmp = prev;
    }

    ~OffscreenBgraCanvas() noexcept {
        if (dc && old_bmp != nullptr) {
            ::SelectObject(dc.get(), old_bmp);
            old_bmp = nullptr;
        }
    }

    OffscreenBgraCanvas(const OffscreenBgraCanvas&) = delete;
    OffscreenBgraCanvas& operator=(const OffscreenBgraCanvas&) = delete;

    bool valid() const noexcept { return static_cast<bool>(dc) && static_cast<bool>(dib); }
};

struct ScopedSubscription {
    NoteStore* store = nullptr;
    SubscriptionId id = kInvalidSubscriptionId;

    ScopedSubscription(NoteStore& s, SubscriptionId sub_id) noexcept : store(&s), id(sub_id) {}
    ~ScopedSubscription() noexcept {
        if (store != nullptr && id != kInvalidSubscriptionId) {
            store->unsubscribe(id);
        }
    }

    ScopedSubscription(const ScopedSubscription&) = delete;
    ScopedSubscription& operator=(const ScopedSubscription&) = delete;

    bool valid() const noexcept { return id != kInvalidSubscriptionId; }
};

POINT target_center_client_px(const CodeCopyHitTarget& target, float scroll_y_dip) noexcept {
    return POINT{
        kViewLeftPx + static_cast<int>(std::lround(target.rect.x + target.rect.width * 0.5f)),
        kViewTopPx +
            static_cast<int>(std::lround((target.rect.y + target.rect.height * 0.5f) - scroll_y_dip)),
    };
}

const CodeCopyHitTarget* find_target_by_block(const ViewLayout& layout,
                                              std::size_t block_index) noexcept {
    for (const CodeCopyHitTarget& target : layout.code_copy_targets) {
        if (target.block_index == block_index) {
            return &target;
        }
    }
    return nullptr;
}

}  // namespace

TEST(Md2_NotePaneCopy, FailedCallbackEmptyCodeAndEventTransitionsClearFeedbackAndTimer) {
    // Arrange
    auto dwrite = create_dwrite_factory();
    REQUIRE(static_cast<bool>(dwrite));

    FontLoader fonts{};
    REQUIRE(fonts.load_default(dwrite.get()));
    ScopedHiddenWindow host(L"Md2CopyLifecycle");
    REQUIRE(host.valid());

    NoteStore store{};
    bool should_succeed = false;
    std::vector<std::string> payloads;

    NotePaneView pane{};
    REQUIRE(pane.create(host.hwnd(), dwrite.get(), &fonts, &default_win98_theme(), 1.0f));

    const ScopedSubscription sub(
        store, store.subscribe([&](const NoteEvent& ev) { pane.on_note_store_event(store, ev); }));
    REQUIRE(sub.valid());

    NotePaneCallbacks cbs{};
    cbs.on_copy_code = [&](std::string_view utf8_text) -> bool {
        payloads.emplace_back(utf8_text);
        return should_succeed;
    };
    pane.set_callbacks(std::move(cbs));

    const OpenNoteResult opened = store.open_note(
        "C:\\Sandbox\\snippet.md", "c:\\sandbox\\snippet.md", "```cpp\nint a = 1;\n```\n\n```\n```\n");
    REQUIRE(opened.ok);
    const NoteId nid = opened.note_id;
    REQUIRE(nid != kInvalidNoteId);

    constexpr RectDip kPanelRect{0.0f, 0.0f, 540.0f, 420.0f};
    pane.bind_note(store, nid);
    REQUIRE(!pane.is_edit_mode());
    (void)pane.update_layout(store, kPanelRect, RectDip{}, false, 1.0f);
    REQUIRE(pane.view_layout().code_copy_targets.size() == 2u);

    // Act & Assert 1: Failed callback consumes click but never arms feedback or timer.
    const CodeCopyHitTarget t0 = pane.view_layout().code_copy_targets[0];
    const CodeCopyHitTarget t1 = pane.view_layout().code_copy_targets[1];
    const POINT p0 = target_center_client_px(t0, pane.view_scroll_y_dip());
    const POINT p1 = target_center_client_px(t1, pane.view_scroll_y_dip());

    should_succeed = false;
    CHECK(pane.handle_lbutton_down(store, p0.x, p0.y));
    REQUIRE(payloads.size() == 1u);
    CHECK_EQ(payloads.back(), std::string("int a = 1;\n"));
    CHECK(!pane.copied_code_block_index().has_value());
    CHECK(!pane.handle_timer(NotePaneView::kCodeCopyFeedbackTimerId));

    // Act & Assert 2: Empty fenced code block copies exact empty string and arms feedback.
    should_succeed = true;
    CHECK(pane.handle_lbutton_down(store, p1.x, p1.y));
    REQUIRE(payloads.size() == 2u);
    CHECK_EQ(payloads.back(), std::string(""));
    const std::optional<std::size_t> copied_empty = pane.copied_code_block_index();
    REQUIRE(copied_empty.has_value());
    CHECK_EQ(*copied_empty, t1.block_index);

    // Act & Assert 3: NoteContentChanged (update_body) clears feedback and disarms timer.
    CHECK(pane.handle_lbutton_down(store, p0.x, p0.y));
    const std::optional<std::size_t> copied_content = pane.copied_code_block_index();
    REQUIRE(copied_content.has_value());
    CHECK_EQ(*copied_content, t0.block_index);
    REQUIRE(store.update_body(nid, "```cpp\nint b = 2;\n```\n"));
    CHECK(!pane.copied_code_block_index().has_value());
    CHECK(!pane.handle_timer(NotePaneView::kCodeCopyFeedbackTimerId));

    // Act & Assert 4: NoteReloaded (apply_external_reload) clears feedback and disarms timer.
    (void)pane.update_layout(store, kPanelRect, RectDip{}, false, 1.0f);
    REQUIRE(pane.view_layout().code_copy_targets.size() == 1u);
    const CodeCopyHitTarget t0_b = pane.view_layout().code_copy_targets[0];
    const POINT p0_b = target_center_client_px(t0_b, pane.view_scroll_y_dip());
    CHECK(pane.handle_lbutton_down(store, p0_b.x, p0_b.y));
    const std::optional<std::size_t> copied_reload = pane.copied_code_block_index();
    REQUIRE(copied_reload.has_value());
    CHECK_EQ(*copied_reload, t0_b.block_index);
    REQUIRE(store.apply_external_reload(nid, "```cpp\nint c = 3;\n```\n"));
    CHECK(!pane.copied_code_block_index().has_value());
    CHECK(!pane.handle_timer(NotePaneView::kCodeCopyFeedbackTimerId));

    // Act & Assert 5: Entering Edit Mode clears feedback and disarms timer.
    (void)pane.update_layout(store, kPanelRect, RectDip{}, false, 1.0f);
    REQUIRE(pane.view_layout().code_copy_targets.size() == 1u);
    const CodeCopyHitTarget t0_c = pane.view_layout().code_copy_targets[0];
    const POINT p0_c = target_center_client_px(t0_c, pane.view_scroll_y_dip());
    CHECK(pane.handle_lbutton_down(store, p0_c.x, p0_c.y));
    REQUIRE(pane.copied_code_block_index().has_value());
    pane.set_edit_mode(store, true);
    CHECK(pane.is_edit_mode());
    CHECK(!pane.copied_code_block_index().has_value());
    CHECK(!pane.handle_timer(NotePaneView::kCodeCopyFeedbackTimerId));

    // Act & Assert 6: Returning to View Mode, re-arming, and calling destroy() twice stays clean.
    pane.set_edit_mode(store, false);
    (void)pane.update_layout(store, kPanelRect, RectDip{}, false, 1.0f);
    REQUIRE(pane.view_layout().code_copy_targets.size() == 1u);
    const CodeCopyHitTarget t0_d = pane.view_layout().code_copy_targets[0];
    const POINT p0_d = target_center_client_px(t0_d, pane.view_scroll_y_dip());
    CHECK(pane.handle_lbutton_down(store, p0_d.x, p0_d.y));
    CHECK_EQ(payloads.back(), std::string("int c = 3;\n"));
    REQUIRE(pane.copied_code_block_index().has_value());

    pane.destroy();
    pane.destroy();
    CHECK(!pane.copied_code_block_index().has_value());
    CHECK(!pane.handle_timer(NotePaneView::kCodeCopyFeedbackTimerId));
}

TEST(Md2_NotePaneCopy, MetadataFormatFlipClearsCopyFeedbackAndDisarmsTimer) {
    // Arrange
    auto dwrite = create_dwrite_factory();
    REQUIRE(static_cast<bool>(dwrite));

    FontLoader fonts{};
    REQUIRE(fonts.load_default(dwrite.get()));
    ScopedHiddenWindow host(L"Md2CopyMetadataFlip");
    REQUIRE(host.valid());

    NoteStore store{};
    std::vector<std::string> payloads;

    NotePaneView pane{};
    REQUIRE(pane.create(host.hwnd(), dwrite.get(), &fonts, &default_win98_theme(), 1.0f));

    const ScopedSubscription sub(
        store, store.subscribe([&](const NoteEvent& ev) { pane.on_note_store_event(store, ev); }));
    REQUIRE(sub.valid());

    NotePaneCallbacks cbs{};
    cbs.on_copy_code = [&](std::string_view utf8_text) -> bool {
        payloads.emplace_back(utf8_text);
        return true;
    };
    pane.set_callbacks(std::move(cbs));

    const OpenNoteResult opened =
        store.open_note("C:\\Sandbox\\doc.md", "c:\\sandbox\\doc.md", "```cpp\nint x = 1;\n```\n");
    REQUIRE(opened.ok);
    const NoteId nid = opened.note_id;

    constexpr RectDip kPanelRect{0.0f, 0.0f, 540.0f, 420.0f};
    pane.bind_note(store, nid);
    (void)pane.update_layout(store, kPanelRect, RectDip{}, false, 1.0f);
    REQUIRE(pane.view_layout().code_copy_targets.size() == 1u);

    const CodeCopyHitTarget target = pane.view_layout().code_copy_targets[0];
    const POINT pt = target_center_client_px(target, pane.view_scroll_y_dip());
    CHECK(pane.handle_lbutton_down(store, pt.x, pt.y));
    const std::optional<std::size_t> copied_meta = pane.copied_code_block_index();
    REQUIRE(copied_meta.has_value());
    CHECK_EQ(*copied_meta, target.block_index);

    // Act: Rename .md -> .txt via in-memory Save As (emits NoteMetadataChanged).
    const SaveAsCommitResult res =
        store.commit_save_as(nid, "C:\\Sandbox\\doc.txt", "c:\\sandbox\\doc.txt");
    REQUIRE(res.ok && res.format_changed);
    (void)pane.update_layout(store, kPanelRect, RectDip{}, false, 1.0f);

    // Assert: Format flip must clear stale copy feedback and disarm the feedback timer.
    CHECK(!pane.copied_code_block_index().has_value());
    CHECK(!pane.handle_timer(NotePaneView::kCodeCopyFeedbackTimerId));

    pane.destroy();
}

TEST(Md2_NotePaneCopy, SameNoteRevisionShiftClearsStaleCopiedBlockIndex) {
    // Arrange: Intentionally do NOT subscribe on_note_store_event.
    auto dwrite = create_dwrite_factory();
    REQUIRE(static_cast<bool>(dwrite));

    FontLoader fonts{};
    REQUIRE(fonts.load_default(dwrite.get()));
    ScopedHiddenWindow host(L"Md2CopyRevShift");
    REQUIRE(host.valid());

    NoteStore store{};
    std::vector<std::string> payloads;

    NotePaneView pane{};
    REQUIRE(pane.create(host.hwnd(), dwrite.get(), &fonts, &default_win98_theme(), 1.0f));

    NotePaneCallbacks cbs{};
    cbs.on_copy_code = [&](std::string_view utf8_text) -> bool {
        payloads.emplace_back(utf8_text);
        return true;
    };
    pane.set_callbacks(std::move(cbs));

    const NoteId nid = store.create_temporary_note();
    REQUIRE(nid != kInvalidNoteId);
    REQUIRE(store.update_body(nid, "```txt\nfirst\n```\n\nsep\n\n```js\nsecond()\n```\n"));

    constexpr RectDip kPanelRect{0.0f, 0.0f, 540.0f, 420.0f};
    pane.bind_note(store, nid);
    (void)pane.update_layout(store, kPanelRect, RectDip{}, false, 1.0f);
    REQUIRE(pane.view_layout().code_copy_targets.size() == 2u);

    const CodeCopyHitTarget t1 = pane.view_layout().code_copy_targets[1];
    CHECK_EQ(t1.block_index, std::size_t{2});
    const POINT p1 = target_center_client_px(t1, pane.view_scroll_y_dip());
    CHECK(pane.handle_lbutton_down(store, p1.x, p1.y));
    const std::optional<std::size_t> copied_rev = pane.copied_code_block_index();
    REQUIRE(copied_rev.has_value());
    CHECK_EQ(*copied_rev, std::size_t{2});

    // Act: Replace note body so block 2 is now a completely different code block at a new revision.
    REQUIRE(store.update_body(nid, "intro\n\nmore\n\n```py\nintruder()\n```\n"));
    pane.bind_note(store, nid);
    (void)pane.update_layout(store, kPanelRect, RectDip{}, false, 1.0f);

    // Assert: Stale copied block index from prior content_revision must be cleared and disarmed.
    CHECK(!pane.copied_code_block_index().has_value());
    CHECK(!pane.handle_timer(NotePaneView::kCodeCopyFeedbackTimerId));

    pane.destroy();
}

TEST(Md2_NotePaneCopy, MultiBlockScrollClippedHeaderScrollbarGuardsTooltipAndSplitterReflow) {
    // Arrange
    auto dwrite = create_dwrite_factory();
    REQUIRE(static_cast<bool>(dwrite));

    FontLoader fonts{};
    REQUIRE(fonts.load_default(dwrite.get()));
    ScopedHiddenWindow host(L"Md2CopyScrollReflow");
    REQUIRE(host.valid());

    std::string md = "# Top\n\n```cpp\nint alpha = 1;\n```\n\n";
    for (int i = 0; i < 14; ++i) {
        md += "Filler paragraph line " + std::to_string(i) +
              " to create vertical scroll room.\n\n";
    }
    md += "```rust\nfn beta() {}\n```\n";

    NoteStore store{};
    const NoteId nid = store.create_temporary_note();
    REQUIRE(nid != kInvalidNoteId);
    REQUIRE(store.update_body(nid, md));

    std::vector<std::string> payloads;
    NotePaneView pane{};
    REQUIRE(pane.create(host.hwnd(), dwrite.get(), &fonts, &default_win98_theme(), 1.0f));

    NotePaneCallbacks cbs{};
    cbs.on_copy_code = [&](std::string_view utf8_text) -> bool {
        payloads.emplace_back(utf8_text);
        return true;
    };
    pane.set_callbacks(std::move(cbs));

    constexpr RectDip kWideRect{0.0f, 0.0f, 540.0f, 240.0f};
    constexpr RectDip kNarrowRect{0.0f, 0.0f, 72.0f, 240.0f};
    pane.bind_note(store, nid);
    (void)pane.update_layout(store, kWideRect, RectDip{}, false, 1.0f);
    REQUIRE(pane.view_layout().code_copy_targets.size() == 2u);

    const CodeCopyHitTarget target_a = pane.view_layout().code_copy_targets[0];
    const CodeCopyHitTarget target_b = pane.view_layout().code_copy_targets[1];
    CHECK_EQ(target_a.block_index, std::size_t{1});
    CHECK(target_b.block_index > std::size_t{2});

    // Act 1: Click Block A copy button.
    const POINT pa = target_center_client_px(target_a, pane.view_scroll_y_dip());
    REQUIRE(pa.x >= kViewLeftPx && pa.x < kPanelWidth540ScrollbarLeftPx);
    REQUIRE(pa.y >= kViewTopPx && pa.y < 238);
    CHECK(pane.handle_lbutton_down(store, pa.x, pa.y));
    const std::optional<std::size_t> copied_a = pane.copied_code_block_index();
    REQUIRE(copied_a.has_value());
    CHECK_EQ(*copied_a, target_a.block_index);
    REQUIRE(!payloads.empty());
    CHECK_EQ(payloads.back(), std::string("int alpha = 1;\n"));

    // Act 2: Scroll Block A strictly above view_area_px_.top while bringing Block B into view.
    pane.scroll_view_by((target_b.rect.y - 60.0f) - pane.view_scroll_y_dip());
    const float scrolled_a_bottom_px =
        static_cast<float>(kViewTopPx) +
        (target_a.rect.y + target_a.rect.height - pane.view_scroll_y_dip());
    CHECK(scrolled_a_bottom_px < static_cast<float>(kViewTopPx));

    // Guard checks: header bar, Block A's pre-scroll Y, and active scrollbar strip.
    const std::size_t payload_count_before = payloads.size();
    (void)pane.handle_lbutton_down(store, 120, 14);
    (void)pane.handle_lbutton_down(store, pa.x, pa.y);
    (void)pane.handle_lbutton_down(store, 530, 120);
    (void)pane.handle_lbutton_up(store, 530, 120);
    CHECK_EQ(payloads.size(), payload_count_before);

    // Ensure Block B is cleanly positioned in case clicking the scrollbar track paged the view.
    pane.scroll_view_by((target_b.rect.y - 60.0f) - pane.view_scroll_y_dip());
    const POINT pb = target_center_client_px(target_b, pane.view_scroll_y_dip());
    REQUIRE(pb.x >= kViewLeftPx && pb.x < kPanelWidth540ScrollbarLeftPx);
    REQUIRE(pb.y >= kViewTopPx && pb.y < 238);

    // Hover cursor, tooltip anchor bounds, and atomic feedback transition from Block A to Block B.
    CHECK(pane.wants_hand_cursor(store, pb.x, pb.y));
    const std::optional<NotePaneTooltipHit> tip = pane.hit_test_tooltip(store, pb.x, pb.y);
    REQUIRE(tip.has_value());
    CHECK(tip->text == L"Copy code");
    CHECK(tip->anchor_client_rc.top >= kViewTopPx && tip->anchor_client_rc.bottom <= 238);

    CHECK(pane.handle_lbutton_down(store, pb.x, pb.y));
    const std::optional<std::size_t> copied_b = pane.copied_code_block_index();
    REQUIRE(copied_b.has_value());
    CHECK_EQ(*copied_b, target_b.block_index);
    CHECK_EQ(payloads.back(), std::string("fn beta() {}\n"));

    // Act 3: Simulate deferred splitter drag to narrow width, then commit layout rebuild.
    (void)pane.update_layout(store, kNarrowRect, RectDip{}, false, 1.0f, nullptr,
                             /*rebuild_view_layout=*/false);
    (void)pane.update_layout(store, kNarrowRect, RectDip{}, false, 1.0f, nullptr,
                             /*rebuild_view_layout=*/true);
    const CodeCopyHitTarget* target_b_narrow_ptr =
        find_target_by_block(pane.view_layout(), target_b.block_index);
    REQUIRE(target_b_narrow_ptr != nullptr);
    const CodeCopyHitTarget target_b_narrow = *target_b_narrow_ptr;
    REQUIRE(target_b.block_index < pane.view_layout().blocks.size());
    const LaidOutBlock& blk_b_narrow = pane.view_layout().blocks[target_b.block_index];
    CHECK(target_b_narrow.rect.x + target_b_narrow.rect.width <=
          blk_b_narrow.well_rect.x + blk_b_narrow.well_rect.width + 0.01f);
    const std::optional<std::size_t> copied_narrow = pane.copied_code_block_index();
    REQUIRE(copied_narrow.has_value());
    CHECK_EQ(*copied_narrow, target_b.block_index);

    // Act 4: Widen back to 540x240, verify geometry restoration, stale-X miss, wide-X hit, timer.
    (void)pane.update_layout(store, kWideRect, RectDip{}, false, 1.0f, nullptr,
                             /*rebuild_view_layout=*/true);
    const CodeCopyHitTarget* target_b_wide_ptr =
        find_target_by_block(pane.view_layout(), target_b.block_index);
    REQUIRE(target_b_wide_ptr != nullptr);
    const CodeCopyHitTarget target_b_wide = *target_b_wide_ptr;
    CHECK(std::fabs(target_b_wide.rect.x - target_b.rect.x) <= 0.01f);

    pane.scroll_view_by((target_b_wide.rect.y - 60.0f) - pane.view_scroll_y_dip());
    const POINT pb_wide = target_center_client_px(target_b_wide, pane.view_scroll_y_dip());
    const POINT pb_narrow_x = target_center_client_px(target_b_narrow, pane.view_scroll_y_dip());
    REQUIRE(pb_wide.x >= kViewLeftPx && pb_wide.x < kPanelWidth540ScrollbarLeftPx);
    REQUIRE(pb_wide.y >= kViewTopPx && pb_wide.y < 238);

    const std::size_t before_miss = payloads.size();
    CHECK(!pane.handle_lbutton_down(store, pb_narrow_x.x, pb_wide.y));
    CHECK_EQ(payloads.size(), before_miss);

    CHECK(pane.handle_lbutton_down(store, pb_wide.x, pb_wide.y));
    CHECK_EQ(payloads.size(), before_miss + 1u);
    CHECK_EQ(payloads.back(), std::string("fn beta() {}\n"));

    CHECK(pane.handle_timer(NotePaneView::kCodeCopyFeedbackTimerId));
    CHECK(!pane.copied_code_block_index().has_value());

    pane.destroy();
}

TEST(Md2_NotePaneCopy, Scale48CodeBlocksScrollbarFlipBurstAndGdiStability) {
    // Arrange
    auto d2d = create_d2d_factory();
    auto dwrite = create_dwrite_factory();
    REQUIRE(static_cast<bool>(d2d));
    REQUIRE(static_cast<bool>(dwrite));

    FontLoader fonts{};
    REQUIRE(fonts.load_default(dwrite.get()));
    ScopedHiddenWindow host(L"Md2CopyScale48");
    REQUIRE(host.valid());

    auto rt = create_dc_render_target(d2d.get());
    REQUIRE(static_cast<bool>(rt));
    OffscreenBgraCanvas canvas(540, 300);
    REQUIRE(canvas.valid());

    std::string md48;
    md48.reserve(48u * 48u);
    for (int i = 0; i < 48; ++i) {
        md48 += "## Sec " + std::to_string(i) + "\n\n```txt\nblock_" + std::to_string(i) +
                "\n```\n\n";
    }

    NoteStore store{};
    const NoteId n48 = store.create_temporary_note();
    const NoteId n1 = store.create_temporary_note();
    REQUIRE(n48 != kInvalidNoteId);
    REQUIRE(n1 != kInvalidNoteId);
    REQUIRE(store.update_body(n48, md48));
    REQUIRE(store.update_body(n1, "# Single\n\n```cpp\nint solo = 42;\n```\n"));

    bool allow_copy = true;
    std::string last_payload;
    std::size_t copy_calls = 0;

    NotePaneView pane{};
    REQUIRE(pane.create(host.hwnd(), dwrite.get(), &fonts, &default_win98_theme(), 1.0f));

    NotePaneCallbacks cbs{};
    cbs.on_copy_code = [&](std::string_view utf8_text) -> bool {
        ++copy_calls;
        last_payload.assign(utf8_text);
        return allow_copy;
    };
    pane.set_callbacks(std::move(cbs));

    // Warm up on the 48-code-block note at 540x300 DIP and record baseline GDI handle count.
    constexpr RectDip kPanel48{0.0f, 0.0f, 540.0f, 300.0f};
    pane.bind_note(store, n48);
    (void)pane.update_layout(store, kPanel48, RectDip{}, false, 1.0f);
    REQUIRE(pane.view_layout().code_copy_targets.size() == 48u);
    REQUIRE(SUCCEEDED(pane.paint(canvas.dc.get(), rt.get(), store)));
    ::GdiFlush();
    const DWORD gdi_warmup = ::GetGuiResources(::GetCurrentProcess(), GR_GDIOBJECTS);

    // Act 1: Scrollbar-flip height resize test (false -> true -> false) on single-block note.
    pane.bind_note(store, n1);
    (void)pane.update_layout(store, RectDip{0.0f, 0.0f, 540.0f, 420.0f}, RectDip{}, false, 1.0f);
    const float full_content_h = pane.view_layout().content_height_dip;
    const float tall_panel_h = full_content_h + 40.0f + kPanelChromeHeightDip;
    const float short_view_h = std::max(48.0f, full_content_h - 40.0f);
    const float short_panel_h = short_view_h + kPanelChromeHeightDip;

    (void)pane.update_layout(store, RectDip{0.0f, 0.0f, 540.0f, tall_panel_h}, RectDip{}, false,
                             1.0f);
    REQUIRE(pane.view_layout().code_copy_targets.size() == 1u);
    const CodeCopyHitTarget t_tall = pane.view_layout().code_copy_targets[0];
    const POINT p_tall = target_center_client_px(t_tall, pane.view_scroll_y_dip());
    CHECK(pane.wants_hand_cursor(store, p_tall.x, p_tall.y));
    const std::optional<NotePaneTooltipHit> tip_tall =
        pane.hit_test_tooltip(store, p_tall.x, p_tall.y);
    REQUIRE(tip_tall.has_value());
    CHECK(tip_tall->text == L"Copy code");
    CHECK(tip_tall->zone_id >= 200);

    (void)pane.update_layout(store, RectDip{0.0f, 0.0f, 540.0f, short_panel_h}, RectDip{}, false,
                             1.0f);
    REQUIRE(pane.view_layout().code_copy_targets.size() == 1u);
    const CodeCopyHitTarget t_short = pane.view_layout().code_copy_targets[0];
    CHECK(kViewLeftPx + static_cast<int>(std::ceil(t_short.rect.x + t_short.rect.width)) <=
          kPanelWidth540ScrollbarLeftPx);
    CHECK(t_short.rect.x < t_tall.rect.x);
    pane.scroll_view_by((t_short.rect.y - 20.0f) - pane.view_scroll_y_dip());
    const POINT p_short = target_center_client_px(t_short, pane.view_scroll_y_dip());
    const int short_bottom_px = kViewTopPx + static_cast<int>(std::floor(short_view_h));
    REQUIRE(p_short.x >= kViewLeftPx && p_short.x < kPanelWidth540ScrollbarLeftPx);
    REQUIRE(p_short.y >= kViewTopPx && p_short.y < short_bottom_px);
    CHECK(pane.wants_hand_cursor(store, p_short.x, p_short.y));
    const std::optional<NotePaneTooltipHit> tip_short =
        pane.hit_test_tooltip(store, p_short.x, p_short.y);
    REQUIRE(tip_short.has_value());
    CHECK(tip_short->text == L"Copy code");
    CHECK(tip_short->zone_id >= 200);

    (void)pane.update_layout(store, RectDip{0.0f, 0.0f, 540.0f, tall_panel_h}, RectDip{}, false,
                             1.0f);
    REQUIRE(pane.view_layout().code_copy_targets.size() == 1u);
    const CodeCopyHitTarget t_restored = pane.view_layout().code_copy_targets[0];
    CHECK(std::fabs(t_restored.rect.x - t_tall.rect.x) <= 0.01f);
    const POINT p_restored = target_center_client_px(t_restored, pane.view_scroll_y_dip());
    CHECK(pane.wants_hand_cursor(store, p_restored.x, p_restored.y));
    const std::optional<NotePaneTooltipHit> tip_restored =
        pane.hit_test_tooltip(store, p_restored.x, p_restored.y);
    REQUIRE(tip_restored.has_value());
    CHECK(tip_restored->text == L"Copy code");
    CHECK(tip_restored->zone_id >= 200);

    // Act 2: Switch back to 48-code-block note and run seeded 48-step copy burst.
    pane.bind_note(store, n48);
    (void)pane.update_layout(store, kPanel48, RectDip{}, false, 1.0f);
    REQUIRE(pane.view_layout().code_copy_targets.size() == 48u);

    std::mt19937 rng(1337u);
    std::uniform_int_distribution<std::size_t> dist(0u, 47u);
    std::optional<std::size_t> last_succeeded_block{};

    for (int step = 0; step < 48; ++step) {
        const std::size_t k = dist(rng);
        const CodeCopyHitTarget target = pane.view_layout().code_copy_targets[k];
        REQUIRE(target.block_index < pane.parsed_document().blocks.size());

        pane.scroll_view_by((target.rect.y - 60.0f) - pane.view_scroll_y_dip());
        const POINT pt = target_center_client_px(target, pane.view_scroll_y_dip());
        REQUIRE(pt.x >= kViewLeftPx && pt.x < kPanelWidth540ScrollbarLeftPx);
        REQUIRE(pt.y >= kViewTopPx && pt.y < 298);

        CHECK(pane.wants_hand_cursor(store, pt.x, pt.y));
        const std::optional<NotePaneTooltipHit> tip = pane.hit_test_tooltip(store, pt.x, pt.y);
        REQUIRE(tip.has_value());
        CHECK(tip->text == L"Copy code");
        const int expected_zone_id = 200 + static_cast<int>(target.block_index % 700u);
        CHECK_EQ(tip->zone_id, expected_zone_id);

        const bool succeed = (step % 2 == 0);
        allow_copy = succeed;
        const std::size_t calls_before = copy_calls;
        CHECK(pane.handle_lbutton_down(store, pt.x, pt.y));
        CHECK_EQ(copy_calls, calls_before + 1u);

        if (succeed) {
            CHECK_EQ(last_payload, pane.parsed_document().blocks[target.block_index].code_text);
            last_succeeded_block = target.block_index;
        }
        CHECK(pane.copied_code_block_index() == last_succeeded_block);

        if ((step + 1) % 8 == 0) {
            const HRESULT hr = pane.paint(canvas.dc.get(), rt.get(), store);
            CHECK(SUCCEEDED(hr));
        }
    }

    // Assert: Timer clears feedback cleanly and GDI handle count does not exceed warmup baseline.
    CHECK(pane.handle_timer(NotePaneView::kCodeCopyFeedbackTimerId));
    CHECK(!pane.copied_code_block_index().has_value());

    ::GdiFlush();
    const DWORD gdi_after = ::GetGuiResources(::GetCurrentProcess(), GR_GDIOBJECTS);
    CHECK(gdi_after <= gdi_warmup);

    pane.destroy();
}

TEST(Md2_NotePaneCopy, PartiallyScrolledCodeCopyTooltipAnchorClampedToViewArea) {
    // Arrange
    auto dwrite = create_dwrite_factory();
    REQUIRE(static_cast<bool>(dwrite));

    FontLoader fonts{};
    REQUIRE(fonts.load_default(dwrite.get()));
    ScopedHiddenWindow host(L"Md2CopyTooltipClamp");
    REQUIRE(host.valid());

    std::string md;
    for (int i = 0; i < 6; ++i) {
        md += "Top filler paragraph " + std::to_string(i) + ".\n\n";
    }
    md += "```cpp\nint clamped = 7;\n```\n\n";
    for (int i = 0; i < 12; ++i) {
        md += "Bottom filler paragraph " + std::to_string(i) + ".\n\n";
    }

    NoteStore store{};
    const NoteId nid = store.create_temporary_note();
    REQUIRE(nid != kInvalidNoteId);
    REQUIRE(store.update_body(nid, md));

    NotePaneView pane{};
    REQUIRE(pane.create(host.hwnd(), dwrite.get(), &fonts, &default_win98_theme(), 1.0f));
    constexpr RectDip kPanelRect{0.0f, 0.0f, 540.0f, 240.0f};
    constexpr int kViewBottomPx = 238;

    pane.bind_note(store, nid);
    (void)pane.update_layout(store, kPanelRect, RectDip{}, false, 1.0f);
    REQUIRE(pane.view_layout().code_copy_targets.size() == 1u);
    const CodeCopyHitTarget target = pane.view_layout().code_copy_targets[0];
    REQUIRE(target.rect.height >= 12.0f);

    // Act 1: Scroll so the top half of the Copy button is clipped above view_area_px_.top.
    const float top_clip_scroll = target.rect.y + target.rect.height * 0.5f;
    pane.scroll_view_by(top_clip_scroll - pane.view_scroll_y_dip());
    const float actual_top_scroll = pane.view_scroll_y_dip();
    const int hover_x =
        kViewLeftPx + static_cast<int>(std::lround(target.rect.x + target.rect.width * 0.5f));
    const int top_visible_y =
        kViewTopPx +
        static_cast<int>(std::floor((target.rect.y + target.rect.height * 0.75f) - actual_top_scroll));
    REQUIRE(top_visible_y >= kViewTopPx && top_visible_y < kViewBottomPx);

    const std::optional<NotePaneTooltipHit> tip_top =
        pane.hit_test_tooltip(store, hover_x, top_visible_y);
    REQUIRE(tip_top.has_value());
    CHECK(tip_top->text == L"Copy code");
    CHECK(tip_top->anchor_client_rc.top >= kViewTopPx);
    CHECK(tip_top->anchor_client_rc.bottom <= kViewBottomPx);
    CHECK(tip_top->anchor_client_rc.top < tip_top->anchor_client_rc.bottom);

    // Act 2: Scroll so the bottom half of the Copy button is clipped below view_area_px_.bottom.
    const float view_h_dip = static_cast<float>(kViewBottomPx - kViewTopPx);
    const float bottom_clip_scroll =
        (target.rect.y + target.rect.height * 0.5f) - view_h_dip;
    pane.scroll_view_by(bottom_clip_scroll - pane.view_scroll_y_dip());
    const float actual_bottom_scroll = pane.view_scroll_y_dip();
    const int bottom_visible_y =
        kViewTopPx +
        static_cast<int>(std::floor((target.rect.y + target.rect.height * 0.25f) - actual_bottom_scroll));
    REQUIRE(bottom_visible_y >= kViewTopPx && bottom_visible_y < kViewBottomPx);

    const std::optional<NotePaneTooltipHit> tip_bottom =
        pane.hit_test_tooltip(store, hover_x, bottom_visible_y);
    REQUIRE(tip_bottom.has_value());
    CHECK(tip_bottom->text == L"Copy code");
    CHECK(tip_bottom->anchor_client_rc.top >= kViewTopPx);
    CHECK(tip_bottom->anchor_client_rc.bottom <= kViewBottomPx);
    CHECK(tip_bottom->anchor_client_rc.top < tip_bottom->anchor_client_rc.bottom);

    pane.destroy();
}
