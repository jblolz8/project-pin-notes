#include "TestFramework.hpp"
#include "PlatformTestHelpers.hpp"

#include "platform/FileWatcher.hpp"
#include "platform/Win32Handles.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <unknwn.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace {

using pin_notes::platform::FileWatcher;
using pin_notes::platform::FileWatcherStatus;
using pin_notes::platform::UniqueComPtr;
using pin_notes::platform::UniqueHModule;
using pin_notes::platform::WatchedFileEntry;
using pin_notes::platform::kMaxWatchedDirs;
using pin_notes::test_platform::ScopedHiddenWindow;
using pin_notes::test_platform::ScopedTempDir;

static_assert(kMaxWatchedDirs == 62, "FileWatcher kMaxWatchedDirs must match Win32 cap 62");

struct MockComCounters {
    int add_ref_calls = 0;
    int release_calls = 0;
    int destroyed_count = 0;
};

class MockComObject final : public IUnknown {
public:
    MockComObject(MockComCounters* counters, int tag) noexcept
        : counters_(counters), tag_(tag) {}

    ULONG STDMETHODCALLTYPE AddRef() noexcept override {
        ++ref_count_;
        if (counters_ != nullptr) {
            ++counters_->add_ref_calls;
        }
        return ref_count_;
    }

    ULONG STDMETHODCALLTYPE Release() noexcept override {
        if (counters_ != nullptr) {
            ++counters_->release_calls;
        }
        const ULONG remaining = --ref_count_;
        if (remaining == 0 && counters_ != nullptr) {
            ++counters_->destroyed_count;
        }
        return remaining;
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) noexcept override {
        if (ppv == nullptr) {
            return E_POINTER;
        }
        if (riid == IID_IUnknown) {
            *ppv = static_cast<IUnknown*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }

    int tag() const noexcept { return tag_; }
    ULONG ref_count() const noexcept { return ref_count_; }

private:
    MockComCounters* counters_ = nullptr;
    int tag_ = 0;
    ULONG ref_count_ = 1;
};

template <typename T>
void self_move_assign(T& target, T& source) noexcept {
    target = std::move(source);
}

}  // namespace

TEST(Slice31_Win32Handles, UniqueComPtrRefCountMoveSelfMoveResetReleasePutAndSwap) {
    static_assert(!std::is_copy_constructible_v<UniqueComPtr<MockComObject>>);
    static_assert(!std::is_copy_assignable_v<UniqueComPtr<MockComObject>>);
    static_assert(std::is_move_constructible_v<UniqueComPtr<MockComObject>>);
    static_assert(std::is_move_assignable_v<UniqueComPtr<MockComObject>>);

    MockComCounters counters{};
    MockComObject obj1{&counters, 11};
    MockComObject obj2{&counters, 22};
    MockComObject obj3{&counters, 33};
    MockComObject obj4{&counters, 44};

    {
        UniqueComPtr<MockComObject> empty{};
        CHECK(!static_cast<bool>(empty));
        CHECK(empty.get() == nullptr);

        UniqueComPtr<MockComObject> p1{&obj1};
        CHECK(static_cast<bool>(p1));
        CHECK(p1.get() == &obj1);
        CHECK_EQ(p1->tag(), 11);
        CHECK_EQ((*p1).tag(), 11);

        // Move construct transfers ownership without calling Release.
        UniqueComPtr<MockComObject> p2{std::move(p1)};
        CHECK(!static_cast<bool>(p1));
        CHECK(p1.get() == nullptr);
        CHECK(p2.get() == &obj1);
        CHECK_EQ(counters.release_calls, 0);

        // Self-move assignment is a safe no-op.
        self_move_assign(p2, p2);
        CHECK(p2.get() == &obj1);
        CHECK_EQ(counters.release_calls, 0);

        // Self-reset is a safe no-op.
        p2.reset(&obj1);
        CHECK(p2.get() == &obj1);
        CHECK_EQ(counters.release_calls, 0);

        // Move assignment onto occupied pointer releases prior target exactly once.
        UniqueComPtr<MockComObject> p3{&obj2};
        p3 = std::move(p2);
        CHECK(!static_cast<bool>(p2));
        CHECK(p3.get() == &obj1);
        CHECK_EQ(counters.release_calls, 1);
        CHECK_EQ(obj2.ref_count(), ULONG{0});
        CHECK_EQ(obj1.ref_count(), ULONG{1});

        // put() releases prior pointer BEFORE returning &ptr_ so out-params never leak.
        MockComObject** slot = p3.put();
        REQUIRE(slot != nullptr);
        CHECK(*slot == nullptr);
        CHECK(!static_cast<bool>(p3));
        CHECK_EQ(counters.release_calls, 2);
        CHECK_EQ(obj1.ref_count(), ULONG{0});
        *slot = &obj3;
        CHECK(p3.get() == &obj3);

        // put_void() releases prior pointer BEFORE returning void**.
        void** vslot = p3.put_void();
        REQUIRE(vslot != nullptr);
        CHECK(*vslot == nullptr);
        CHECK_EQ(counters.release_calls, 3);
        CHECK_EQ(obj3.ref_count(), ULONG{0});
        *vslot = &obj4;
        CHECK(p3.get() == &obj4);

        // swap() exchanges pointers without calling Release.
        UniqueComPtr<MockComObject> p4{};
        p3.swap(p4);
        CHECK(!static_cast<bool>(p3));
        CHECK(p4.get() == &obj4);
        CHECK_EQ(counters.release_calls, 3);

        // release() detaches without calling Release.
        MockComObject* detached = p4.release();
        CHECK(detached == &obj4);
        CHECK(!static_cast<bool>(p4));
        CHECK_EQ(counters.release_calls, 3);

        // Re-adopt and let destructor release.
        p4.reset(detached);
        CHECK(p4.get() == &obj4);
    }

    CHECK_EQ(counters.release_calls, 4);
    CHECK_EQ(counters.destroyed_count, 4);
    CHECK_EQ(obj4.ref_count(), ULONG{0});
}

TEST(Slice31_Win32Handles, UniqueHModuleLifecycleMoveSwapAndFreeLibrary) {
    static_assert(!std::is_copy_constructible_v<UniqueHModule>);
    static_assert(!std::is_copy_assignable_v<UniqueHModule>);
    static_assert(std::is_move_constructible_v<UniqueHModule>);
    static_assert(std::is_move_assignable_v<UniqueHModule>);

    UniqueHModule empty{};
    CHECK(!static_cast<bool>(empty));
    CHECK(empty.get() == nullptr);

    HMODULE raw1 = ::LoadLibraryExW(L"version.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    REQUIRE(raw1 != nullptr);
    UniqueHModule mod1{raw1};
    CHECK(static_cast<bool>(mod1));
    CHECK(mod1.get() == raw1);

    // Self-move preserves module handle.
    self_move_assign(mod1, mod1);
    CHECK(mod1.get() == raw1);

    // Move construction transfers ownership.
    UniqueHModule mod2{std::move(mod1)};
    CHECK(!static_cast<bool>(mod1));
    CHECK(mod2.get() == raw1);

    // Occupied put() frees prior module ref and accepts new module.
    HMODULE raw2 = ::LoadLibraryExW(L"version.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    REQUIRE(raw2 != nullptr);
    HMODULE* slot = mod2.put();
    REQUIRE(slot != nullptr);
    CHECK(*slot == nullptr);
    *slot = raw2;
    CHECK(mod2.get() == raw2);

    // swap() and explicit reset().
    mod1.swap(mod2);
    CHECK(mod1.get() == raw2);
    CHECK(!static_cast<bool>(mod2));

    mod1.reset();
    CHECK(!static_cast<bool>(mod1));
}

TEST(Slice31_FileWatcherStatus, TracksActiveSkippedOverCap63DirsFailedDirAndResetsOnStop) {
    ScopedTempDir tmp(L"WatcherStatus");
    REQUIRE(!tmp.path().empty());

    constexpr std::size_t kTotalDirs = 63;
    std::vector<std::wstring> dirs;
    dirs.reserve(kTotalDirs);
    for (std::size_t i = 0; i < kTotalDirs; ++i) {
        std::wstring dir = tmp.path() + L"\\d_" + std::to_wstring(i);
        REQUIRE(::CreateDirectoryW(dir.c_str(), nullptr) != FALSE);
        dirs.push_back(std::move(dir));
    }

    ScopedHiddenWindow win(L"StatusWin");
    REQUIRE(win.hwnd() != nullptr);

    FileWatcher watcher{};
    CHECK_EQ(watcher.status().active_dirs, std::size_t{0});
    CHECK_EQ(watcher.status().skipped_over_cap_dirs, std::size_t{0});
    CHECK_EQ(watcher.status().failed_dirs, std::size_t{0});

    REQUIRE(watcher.start(win.hwnd(), WM_APP + 350));
    CHECK_EQ(watcher.status().active_dirs, std::size_t{0});
    CHECK_EQ(watcher.status().skipped_over_cap_dirs, std::size_t{0});
    CHECK_EQ(watcher.status().failed_dirs, std::size_t{0});

    // 1. Exactly 62 distinct dirs -> all 62 active, 0 skipped, 0 failed.
    {
        std::vector<WatchedFileEntry> entries;
        entries.reserve(62);
        for (std::size_t i = 0; i < 62; ++i) {
            entries.push_back(WatchedFileEntry{"", dirs[i] + L"\\note.md"});
        }
        watcher.set_watched_files(std::move(entries));
        const FileWatcherStatus st = watcher.status();
        CHECK_EQ(st.active_dirs, std::size_t{62});
        CHECK_EQ(st.skipped_over_cap_dirs, std::size_t{0});
        CHECK_EQ(st.failed_dirs, std::size_t{0});
    }

    // 2. 63 distinct dirs (with 2 files in the 63rd dir) -> 62 active, 1 skipped dir, 0 failed.
    {
        std::vector<WatchedFileEntry> entries;
        entries.reserve(64);
        for (std::size_t i = 0; i < kTotalDirs; ++i) {
            entries.push_back(WatchedFileEntry{"", dirs[i] + L"\\note.md"});
        }
        entries.push_back(WatchedFileEntry{"", dirs[62] + L"\\second.md"});
        watcher.set_watched_files(std::move(entries));
        const FileWatcherStatus st = watcher.status();
        CHECK_EQ(st.active_dirs, std::size_t{62});
        CHECK_EQ(st.skipped_over_cap_dirs, std::size_t{1});
        CHECK_EQ(st.failed_dirs, std::size_t{0});
    }

    // 3. Mix of 1 valid dir + 1 nonexistent dir -> active_dirs == 1, failed_dirs == 1, skipped == 0.
    {
        std::vector<WatchedFileEntry> entries;
        entries.push_back(WatchedFileEntry{"", dirs[0] + L"\\note.md"});
        entries.push_back(WatchedFileEntry{"", tmp.path() + L"\\does_not_exist_dir\\missing.md"});
        watcher.set_watched_files(std::move(entries));
        const FileWatcherStatus st = watcher.status();
        CHECK_EQ(st.active_dirs, std::size_t{1});
        CHECK_EQ(st.skipped_over_cap_dirs, std::size_t{0});
        CHECK_EQ(st.failed_dirs, std::size_t{1});
    }

    // 4. stop() resets all status counts back to zero.
    watcher.stop();
    const FileWatcherStatus after_stop = watcher.status();
    CHECK_EQ(after_stop.active_dirs, std::size_t{0});
    CHECK_EQ(after_stop.skipped_over_cap_dirs, std::size_t{0});
    CHECK_EQ(after_stop.failed_dirs, std::size_t{0});
}

TEST(Slice31_Win32Handles, UniqueComPtrSamePointerMoveAssignmentReleasesDuplicateRef) {
    MockComCounters counters{};
    MockComObject shared{&counters, 99};

    {
        UniqueComPtr<MockComObject> a{&shared};
        shared.AddRef();
        UniqueComPtr<MockComObject> b{&shared};
        CHECK_EQ(shared.ref_count(), ULONG{2});
        CHECK_EQ(counters.release_calls, 0);

        // Distinct owners of the same COM interface pointer must release old ref on move-assign.
        a = std::move(b);
        CHECK(!static_cast<bool>(b));
        CHECK(b.get() == nullptr);
        CHECK(a.get() == &shared);
        CHECK_EQ(shared.ref_count(), ULONG{1});
        CHECK_EQ(counters.release_calls, 1);
    }

    CHECK_EQ(shared.ref_count(), ULONG{0});
    CHECK_EQ(counters.release_calls, 2);
    CHECK_EQ(counters.destroyed_count, 1);
}

TEST(Slice31_FileWatcherStatus, FailedDirsDeduplicatesMultipleFilesAndAliasesInSameMissingDir) {
    ScopedTempDir tmp(L"FailedDedup");
    REQUIRE(tmp.valid());

    const std::wstring valid_dir = tmp.create_subdir(L"valid");
    REQUIRE(!valid_dir.empty());

    std::wstring fwd_base = tmp.path();
    for (wchar_t& c : fwd_base) {
        if (c == L'\\') {
            c = L'/';
        }
    }

    ScopedHiddenWindow win(L"FailedDedupWin");
    REQUIRE(win.valid());

    FileWatcher watcher{};
    REQUIRE(watcher.start(win.hwnd(), WM_APP + 351));

    // Three distinct entries (including case and slash aliases) inside one nonexistent folder
    // must count as exactly 1 failed directory, not 3.
    std::vector<WatchedFileEntry> entries;
    entries.push_back(WatchedFileEntry{"", valid_dir + L"\\ok.md"});
    entries.push_back(WatchedFileEntry{"", tmp.path() + L"\\OfflineFolder\\a.md"});
    entries.push_back(WatchedFileEntry{"", tmp.path() + L"\\offlinefolder\\b.md"});
    entries.push_back(WatchedFileEntry{"", fwd_base + L"/OFFLINEFOLDER/c.txt"});

    watcher.set_watched_files(std::move(entries));
    CHECK((watcher.status() == FileWatcherStatus{1, 0, 1}));

    watcher.stop();
    CHECK((watcher.status() == FileWatcherStatus{0, 0, 0}));
}
