#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <unknwn.h>

#include "TestFramework.hpp"
#include "PlatformTestHelpers.hpp"
#include "core/TextUtils.hpp"
#include "platform/FileWatcher.hpp"
#include "platform/Utf8Win32.hpp"
#include "platform/Win32Handles.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <numeric>
#include <optional>
#include <random>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using pin_notes::platform::FileWatcher;
using pin_notes::platform::FileWatcherStatus;
using pin_notes::platform::UniqueComPtr;
using pin_notes::platform::UniqueHandle;
using pin_notes::platform::WatchedFileEntry;
using pin_notes::platform::kMaxWatchedDirs;
using pin_notes::platform::wide_to_utf8;
using pin_notes::test_platform::ScopedHiddenWindow;
using pin_notes::test_platform::ScopedTempDir;
using pin_notes::test_platform::write_file_bytes;

constexpr ULONGLONG kWatcherWaitTimeoutMs = 1000ULL;

bool drain_window_messages(HWND hwnd, UINT msg) {
    bool saw_target = false;
    MSG m{};
    while (::PeekMessageW(&m, hwnd, 0, 0, PM_REMOVE) != FALSE) {
        if (m.message == msg) {
            saw_target = true;
        }
        ::TranslateMessage(&m);
        ::DispatchMessageW(&m);
    }
    return saw_target;
}

void wait_for_message_or_slice(ULONGLONG deadline_ms) noexcept {
    const ULONGLONG now = ::GetTickCount64();
    if (now >= deadline_ms) {
        return;
    }
    const DWORD wait_ms = static_cast<DWORD>(std::min<ULONGLONG>(deadline_ms - now, 20ULL));
    const DWORD wait_res =
        ::MsgWaitForMultipleObjectsEx(0, nullptr, wait_ms, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
    if (wait_res == WAIT_FAILED) {
        ::SwitchToThread();
    }
}

std::optional<std::string> canonical_key_for_wide(std::wstring_view abs_path) {
    const auto utf8 = wide_to_utf8(abs_path);
    if (!utf8.has_value()) {
        return std::nullopt;
    }
    return pin_notes::core::canonicalize_windows_path_key_utf8(*utf8);
}

bool contains_key(const std::vector<std::string>& keys, std::string_view target) {
    return std::find(keys.begin(), keys.end(), target) != keys.end();
}

std::wstring make_upper_slash_alias_path(std::wstring_view dir_path) {
    std::wstring out;
    out.reserve(dir_path.size() + 9);
    for (wchar_t c : dir_path) {
        if (c == L'\\') {
            out.push_back(L'/');
        } else if (c >= L'a' && c <= L'z') {
            out.push_back(static_cast<wchar_t>(c - L'a' + L'A'));
        } else {
            out.push_back(c);
        }
    }
    out.append(L"/alias.md");
    return out;
}

class ReentryComObject final : public IUnknown {
public:
    std::function<void()> on_release;
    int release_calls = 0;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID, void** ppv) override {
        if (ppv == nullptr) {
            return E_POINTER;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override {
        ++ref_count_;
        return ref_count_;
    }

    ULONG STDMETHODCALLTYPE Release() override {
        ++release_calls;
        if (ref_count_ > 0) {
            --ref_count_;
        }
        const ULONG remaining = ref_count_;
        auto callback = std::move(on_release);
        on_release = nullptr;
        if (callback) {
            callback();
        }
        return remaining;
    }

    ULONG ref_count() const noexcept {
        return ref_count_;
    }

private:
    ULONG ref_count_ = 1;
};

}  // namespace

TEST(Slice31_Win32Handles,
     UniqueComPtrReentrancyEmptyMoveAndNullptrAssignUpdatesOwnerBeforeRelease) {
    // Arrange
    ReentryComObject obj1;
    ReentryComObject obj2;
    ReentryComObject obj3;
    ReentryComObject obj4;
    ReentryComObject obj5;
    UniqueComPtr<ReentryComObject> owner{&obj1};

    // Act & Assert — Step 1: put() clears owner before Release() and ignores re-entrant reset().
    bool obj1_saw_null = false;
    obj1.on_release = [&]() {
        obj1_saw_null = (owner.get() == nullptr);
        owner.reset();
    };
    ReentryComObject** slot = owner.put();
    REQUIRE(slot != nullptr);
    CHECK(obj1_saw_null);
    CHECK(owner.get() == nullptr);
    CHECK(*slot == nullptr);
    CHECK_EQ(obj1.release_calls, 1);

    // Step 2: put_void() clears owner before Release().
    *slot = &obj2;
    bool obj2_saw_null = false;
    obj2.on_release = [&]() {
        obj2_saw_null = (owner.get() == nullptr);
    };
    void** vslot = owner.put_void();
    REQUIRE(vslot != nullptr);
    CHECK(obj2_saw_null);
    CHECK(owner.get() == nullptr);
    CHECK(*vslot == nullptr);
    CHECK_EQ(obj2.release_calls, 1);

    // Step 3: move-assignment installs new owner and clears source before releasing old owner.
    *vslot = &obj3;
    UniqueComPtr<ReentryComObject> other{&obj4};
    bool obj3_saw_expected = false;
    obj3.on_release = [&]() {
        obj3_saw_expected = (owner.get() == &obj4 && other.get() == nullptr);
    };
    owner = std::move(other);
    CHECK(obj3_saw_expected);
    CHECK_EQ(obj3.release_calls, 1);
    CHECK_EQ(obj4.release_calls, 0);
    CHECK(owner.get() == &obj4);
    CHECK(!other);

    // Step 4: move-assignment from empty clears owner before Release().
    UniqueComPtr<ReentryComObject> empty{};
    bool obj4_saw_null = false;
    obj4.on_release = [&]() {
        obj4_saw_null = (owner.get() == nullptr);
    };
    owner = std::move(empty);
    CHECK(obj4_saw_null);
    CHECK_EQ(obj4.release_calls, 1);
    CHECK(!owner);

    // Step 5: nullptr assignment clears owner before Release().
    owner.reset(&obj5);
    bool obj5_saw_null = false;
    obj5.on_release = [&]() {
        obj5_saw_null = (owner.get() == nullptr);
    };
    owner = nullptr;
    CHECK(obj5_saw_null);
    CHECK_EQ(obj5.release_calls, 1);
    CHECK(!owner);

    CHECK_EQ(obj1.ref_count(), ULONG{0});
    CHECK_EQ(obj2.ref_count(), ULONG{0});
    CHECK_EQ(obj3.ref_count(), ULONG{0});
    CHECK_EQ(obj4.ref_count(), ULONG{0});
    CHECK_EQ(obj5.ref_count(), ULONG{0});
}

TEST(Slice31_FileWatcherStatus, PreStartFailedOrderRegularFileArmReadAndMalformedPaths) {
    // Arrange
    ScopedTempDir tmp(L"PreAndEdge");
    REQUIRE(tmp.valid());

    std::vector<std::wstring> dirs;
    dirs.reserve(63);
    for (std::size_t i = 0; i < 63; ++i) {
        std::wstring d = tmp.create_subdir(L"d_" + std::to_wstring(i));
        REQUIRE(!d.empty());
        dirs.push_back(std::move(d));
    }

    const std::wstring regular_file = tmp.path() + L"\\regular_file";
    REQUIRE(write_file_bytes(regular_file, "regular file"));
    const std::wstring missing_dir = tmp.path() + L"\\missing";

    ScopedHiddenWindow win(L"EdgeWin");
    REQUIRE(win.valid());

    FileWatcher watcher;

    // (a) Pre-start configuration stays inactive until start() arms it.
    watcher.set_watched_files({WatchedFileEntry{"", dirs[0] + L"\\note.md"}});
    CHECK((watcher.status() == FileWatcherStatus{0, 0, 0}));

    REQUIRE(watcher.start(win.hwnd(), WM_APP + 361));
    CHECK((watcher.status() == FileWatcherStatus{1, 0, 0}));

    // (b) Missing-first alongside 63 valid dirs: failed CreateFileW does not consume a cap slot.
    watcher.set_watched_files({});
    CHECK((watcher.status() == FileWatcherStatus{0, 0, 0}));

    std::vector<WatchedFileEntry> missing_first;
    missing_first.reserve(64);
    missing_first.push_back(WatchedFileEntry{"", missing_dir + L"\\m.md"});
    for (const auto& dir : dirs) {
        missing_first.push_back(WatchedFileEntry{"", dir + L"\\note.md"});
    }
    watcher.set_watched_files(std::move(missing_first));
    CHECK((watcher.status() == FileWatcherStatus{62, 1, 1}));

    // (c) Kept-first cap semantics: 62 existing watches fill the cap before new missing dir runs.
    std::vector<WatchedFileEntry> full_62;
    full_62.reserve(kMaxWatchedDirs);
    for (std::size_t i = 0; i < kMaxWatchedDirs; ++i) {
        full_62.push_back(WatchedFileEntry{"", dirs[i] + L"\\note.md"});
    }
    watcher.set_watched_files(full_62);
    CHECK((watcher.status() == FileWatcherStatus{62, 0, 0}));

    std::vector<WatchedFileEntry> missing_plus_kept62;
    missing_plus_kept62.reserve(kMaxWatchedDirs + 1);
    missing_plus_kept62.push_back(WatchedFileEntry{"", missing_dir + L"\\m.md"});
    for (const auto& entry : full_62) {
        missing_plus_kept62.push_back(entry);
    }
    watcher.set_watched_files(std::move(missing_plus_kept62));
    CHECK((watcher.status() == FileWatcherStatus{62, 1, 0}));

    // (d) arm_read() failure branch when parent path is a regular file rather than a directory.
    watcher.set_watched_files({WatchedFileEntry{"", regular_file + L"\\note.md"}});
    CHECK(watcher.is_running());
    CHECK((watcher.status() == FileWatcherStatus{0, 0, 1}));

    // (e) Malformed paths are ignored cleanly alongside one valid directory watch.
    const std::wstring embedded_nul(L"C:\\a\0b\\c.md", 11);
    watcher.set_watched_files({
        WatchedFileEntry{"", L""},
        WatchedFileEntry{"", embedded_nul},
        WatchedFileEntry{"", L"relative_note.md"},
        WatchedFileEntry{"", dirs[0] + L"\\note.md"},
    });
    CHECK((watcher.status() == FileWatcherStatus{1, 0, 0}));

    watcher.stop();
    CHECK((watcher.status() == FileWatcherStatus{0, 0, 0}));
}

TEST(Slice31_FileWatcherStatus, LiveEvictionCapPromotionRecoveryAndRestartPreservesConfig) {
    // Arrange
    ScopedTempDir tmp(L"EvictPromo");
    REQUIRE(tmp.valid());

    std::vector<std::wstring> dirs;
    dirs.reserve(63);
    for (std::size_t i = 0; i < 63; ++i) {
        std::wstring d = tmp.create_subdir(L"d_" + std::to_wstring(i));
        REQUIRE(!d.empty());
        dirs.push_back(std::move(d));
    }

    ScopedHiddenWindow win1(L"EvictWin1");
    ScopedHiddenWindow win2(L"EvictWin2");
    REQUIRE(win1.valid());
    REQUIRE(win2.valid());

    FileWatcher watcher;

    constexpr UINT kMsg1 = WM_APP + 362;
    constexpr UINT kMsg2 = WM_APP + 363;

    std::vector<WatchedFileEntry> all_entries;
    all_entries.reserve(dirs.size());
    for (const auto& dir : dirs) {
        all_entries.push_back(WatchedFileEntry{"", dir + L"\\note.md"});
    }

    const auto key0 = canonical_key_for_wide(dirs[0] + L"\\note.md");
    const auto key62 = canonical_key_for_wide(dirs[62] + L"\\note.md");
    REQUIRE(key0.has_value());
    REQUIRE(key62.has_value());

    REQUIRE(watcher.start(win1.hwnd(), kMsg1));
    watcher.set_watched_files(all_entries);
    CHECK((watcher.status() == FileWatcherStatus{62, 1, 0}));

    // Act — delete empty d_0 to trigger live watch eviction and dirty notification.
    REQUIRE(::RemoveDirectoryW(dirs[0].c_str()) != FALSE);

    bool saw_d0_dirty = false;
    const ULONGLONG evict_deadline = ::GetTickCount64() + kWatcherWaitTimeoutMs;
    while (true) {
        (void)drain_window_messages(win1.hwnd(), kMsg1);
        const auto dirty = watcher.drain_dirty_keys();
        if (contains_key(dirty, *key0)) {
            saw_d0_dirty = true;
        }
        if (watcher.status().failed_dirs >= std::size_t{1} && saw_d0_dirty) {
            break;
        }
        if (::GetTickCount64() >= evict_deadline) {
            break;
        }
        if (saw_d0_dirty) {
            ::SwitchToThread();
        } else {
            wait_for_message_or_slice(evict_deadline);
        }
    }

    CHECK(watcher.is_running());
    CHECK((watcher.status() == FileWatcherStatus{61, 1, 1}));
    CHECK(saw_d0_dirty);

    // Reapply same 63 entries without recreating d_0 so d_62 promotes into the freed watch slot.
    watcher.set_watched_files(all_entries);
    CHECK((watcher.status() == FileWatcherStatus{62, 0, 1}));

    REQUIRE(write_file_bytes(dirs[62] + L"\\note.md", "promoted"));

    bool saw_d62_dirty = false;
    const ULONGLONG promo_deadline = ::GetTickCount64() + kWatcherWaitTimeoutMs;
    while (true) {
        (void)drain_window_messages(win1.hwnd(), kMsg1);
        const auto dirty = watcher.drain_dirty_keys();
        if (contains_key(dirty, *key62)) {
            saw_d62_dirty = true;
            break;
        }
        if (::GetTickCount64() >= promo_deadline) {
            break;
        }
        wait_for_message_or_slice(promo_deadline);
    }
    CHECK(saw_d62_dirty);

    // Recreate d_0 and reapply: stale failed_dirs clears back to {62, 1, 0}.
    REQUIRE(::CreateDirectoryW(dirs[0].c_str(), nullptr) != FALSE);
    watcher.set_watched_files(all_entries);
    CHECK((watcher.status() == FileWatcherStatus{62, 1, 0}));

    // Stop clears active status while preserving desired_files_ for restart on a new window.
    watcher.stop();
    CHECK((watcher.status() == FileWatcherStatus{0, 0, 0}));

    REQUIRE(watcher.start(win2.hwnd(), kMsg2));
    CHECK((watcher.status() == FileWatcherStatus{62, 1, 0}));

    watcher.stop();
    CHECK((watcher.status() == FileWatcherStatus{0, 0, 0}));
}

TEST(Slice31_FileWatcherStatus, SeededCap62MixedChurnWithCaseAndSlashAliasesConservesCounts) {
    // Arrange
    ScopedTempDir tmp(L"Churn62");
    REQUIRE(tmp.valid());

    constexpr std::size_t kValidPoolSize = 66;
    constexpr std::size_t kMissingPoolSize = 4;

    std::vector<std::wstring> valid_dirs;
    valid_dirs.reserve(kValidPoolSize);
    for (std::size_t i = 0; i < kValidPoolSize; ++i) {
        std::wstring d = tmp.create_subdir(L"d_" + std::to_wstring(i));
        REQUIRE(!d.empty());
        valid_dirs.push_back(std::move(d));
    }

    std::vector<std::wstring> missing_dirs;
    missing_dirs.reserve(kMissingPoolSize);
    for (std::size_t i = 0; i < kMissingPoolSize; ++i) {
        missing_dirs.push_back(tmp.path() + L"\\missing_" + std::to_wstring(i));
    }

    ScopedHiddenWindow win(L"ChurnWin");
    REQUIRE(win.valid());

    FileWatcher watcher;
    REQUIRE(watcher.start(win.hwnd(), WM_APP + 364));

    std::mt19937 rng{0x31F17Eu};
    std::uniform_int_distribution<std::size_t> missing_dist(0, kMissingPoolSize);

    constexpr std::array<std::size_t, 12> kValidCounts = {
        60, 61, 62, 63, 66, 0, 62, 65, 61, 64, 62, 66,
    };

    std::vector<std::size_t> valid_indices(kValidPoolSize);
    std::iota(valid_indices.begin(), valid_indices.end(), std::size_t{0});

    std::vector<std::size_t> missing_indices(kMissingPoolSize);
    std::iota(missing_indices.begin(), missing_indices.end(), std::size_t{0});

    // Act & Assert — 12 seeded mixed churn rounds with case + slash duplicate aliases.
    for (const std::size_t expected_valid_dirs : kValidCounts) {
        std::shuffle(valid_indices.begin(), valid_indices.end(), rng);
        std::shuffle(missing_indices.begin(), missing_indices.end(), rng);
        const std::size_t expected_missing_dirs = missing_dist(rng);

        std::vector<WatchedFileEntry> entries;
        entries.reserve(expected_valid_dirs * 2 + expected_missing_dirs);

        for (std::size_t j = 0; j < expected_valid_dirs; ++j) {
            const std::wstring& dir = valid_dirs[valid_indices[j]];
            entries.push_back(WatchedFileEntry{"", dir + L"\\note.md"});
            if ((j % 2) == 0) {
                entries.push_back(WatchedFileEntry{"", make_upper_slash_alias_path(dir)});
            }
        }
        for (std::size_t j = 0; j < expected_missing_dirs; ++j) {
            entries.push_back(
                WatchedFileEntry{"", missing_dirs[missing_indices[j]] + L"\\note.md"});
        }

        std::shuffle(entries.begin(), entries.end(), rng);
        watcher.set_watched_files(std::move(entries));

        const FileWatcherStatus st = watcher.status();
        const std::size_t expected_unique_dirs = expected_valid_dirs + expected_missing_dirs;

        CHECK(st.active_dirs <= kMaxWatchedDirs);
        CHECK_EQ(st.active_dirs + st.skipped_over_cap_dirs + st.failed_dirs, expected_unique_dirs);
        CHECK(st.active_dirs <= expected_valid_dirs);
        CHECK(st.failed_dirs <= expected_missing_dirs);

        if (expected_missing_dirs == 0) {
            const std::size_t expected_active = std::min(kMaxWatchedDirs, expected_valid_dirs);
            const std::size_t expected_skipped =
                (expected_valid_dirs > kMaxWatchedDirs)
                    ? (expected_valid_dirs - kMaxWatchedDirs)
                    : std::size_t{0};
            CHECK_EQ(st.active_dirs, expected_active);
            CHECK_EQ(st.skipped_over_cap_dirs, expected_skipped);
        }
    }

    watcher.stop();
    CHECK((watcher.status() == FileWatcherStatus{0, 0, 0}));
}
