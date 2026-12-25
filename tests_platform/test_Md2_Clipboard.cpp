#include "TestFramework.hpp"

#include "platform/Clipboard.hpp"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace {

using pin_notes::platform::ClipboardOps;
using pin_notes::platform::copy_utf8_to_clipboard;
using pin_notes::platform::prepare_clipboard_utf16_text;

struct MockClipboardEnv {
    std::vector<wchar_t> storage;
    HGLOBAL fake_handle = reinterpret_cast<HGLOBAL>(static_cast<std::uintptr_t>(0x12340000u));

    bool fail_alloc = false;
    bool fail_lock = false;
    bool fail_open = false;
    bool fail_empty = false;
    bool fail_set_data = false;

    int alloc_calls = 0;
    int lock_calls = 0;
    int unlock_calls = 0;
    int free_calls = 0;
    int open_calls = 0;
    int empty_calls = 0;
    int set_data_calls = 0;
    int close_calls = 0;
    bool unlocked_before_set_data = false;
    bool is_locked = false;
    UINT last_format = 0;
    std::wstring captured_text;

    ClipboardOps make_ops() {
        ClipboardOps ops{};
        ops.global_alloc = [this](UINT /*flags*/, SIZE_T bytes) -> HGLOBAL {
            ++alloc_calls;
            if (fail_alloc) {
                return nullptr;
            }
            storage.assign((bytes + sizeof(wchar_t) - 1u) / sizeof(wchar_t), L'\0');
            return fake_handle;
        };
        ops.global_lock = [this](HGLOBAL h) -> void* {
            ++lock_calls;
            if (fail_lock || h != fake_handle) {
                return nullptr;
            }
            is_locked = true;
            return storage.data();
        };
        ops.global_unlock = [this](HGLOBAL h) -> BOOL {
            ++unlock_calls;
            if (h == fake_handle) {
                is_locked = false;
            }
            return TRUE;
        };
        ops.global_free = [this](HGLOBAL /*h*/) -> HGLOBAL {
            ++free_calls;
            return nullptr;
        };
        ops.open_clipboard = [this](HWND /*owner*/) -> BOOL {
            ++open_calls;
            return fail_open ? FALSE : TRUE;
        };
        ops.empty_clipboard = [this]() -> BOOL {
            ++empty_calls;
            return fail_empty ? FALSE : TRUE;
        };
        ops.set_clipboard_data = [this](UINT fmt, HANDLE mem) -> HANDLE {
            ++set_data_calls;
            last_format = fmt;
            unlocked_before_set_data = !is_locked;
            if (fail_set_data || mem != fake_handle) {
                return nullptr;
            }
            captured_text = storage.data();
            return mem;
        };
        ops.close_clipboard = [this]() -> BOOL {
            ++close_calls;
            return TRUE;
        };
        return ops;
    }
};

}  // namespace

TEST(Md2_Clipboard, PrepareUtf16NormalizesLineEndingsHandlesEmojiAndRejectsInvalidUtf8) {
    const auto lf = prepare_clipboard_utf16_text("a\nb\n");
    REQUIRE(lf.has_value());
    CHECK(*lf == L"a\r\nb\r\n");

    const auto crlf = prepare_clipboard_utf16_text("a\r\nb\r\n");
    REQUIRE(crlf.has_value());
    CHECK(*crlf == L"a\r\nb\r\n");

    const auto leading_lf = prepare_clipboard_utf16_text("\na");
    REQUIRE(leading_lf.has_value());
    CHECK(*leading_lf == L"\r\na");

    const auto lone_cr = prepare_clipboard_utf16_text("a\rb");
    REQUIRE(lone_cr.has_value());
    CHECK(*lone_cr == L"a\r\nb");

    const auto empty = prepare_clipboard_utf16_text("");
    REQUIRE(empty.has_value());
    CHECK(empty->empty());

    const auto emoji = prepare_clipboard_utf16_text("\xF0\x9F\x9A\x80\nx");
    REQUIRE(emoji.has_value());
    CHECK(*emoji == L"\xD83D\xDE80\r\nx");

    const auto invalid = prepare_clipboard_utf16_text("\xFF\xFE");
    CHECK(!invalid.has_value());
}

TEST(Md2_Clipboard, InjectableOwnershipTransferFreesOnFailureAndTransfersOnSuccess) {
    // 1. Success path: unlocked before SetClipboardData, CloseClipboard called, NO GlobalFree.
    {
        MockClipboardEnv env{};
        const bool ok = copy_utf8_to_clipboard(nullptr, "line1\nline2", env.make_ops());
        CHECK(ok);
        CHECK_EQ(env.alloc_calls, 1);
        CHECK_EQ(env.lock_calls, 1);
        CHECK_EQ(env.unlock_calls, 1);
        CHECK_EQ(env.open_calls, 1);
        CHECK_EQ(env.empty_calls, 1);
        CHECK_EQ(env.set_data_calls, 1);
        CHECK_EQ(env.close_calls, 1);
        CHECK_EQ(env.free_calls, 0);
        CHECK(env.unlocked_before_set_data);
        CHECK_EQ(env.last_format, static_cast<UINT>(CF_UNICODETEXT));
        CHECK(env.captured_text == L"line1\r\nline2");
    }

    // 2. Empty payload still succeeds with NUL-terminated buffer and transfers ownership.
    {
        MockClipboardEnv env{};
        const bool ok = copy_utf8_to_clipboard(nullptr, "", env.make_ops());
        CHECK(ok);
        CHECK_EQ(env.free_calls, 0);
        CHECK_EQ(env.close_calls, 1);
        CHECK(env.captured_text.empty());
    }

    // 3. OpenClipboard failure: frees HGLOBAL, does not call Empty/Set/Close.
    {
        MockClipboardEnv env{};
        env.fail_open = true;
        CHECK(!copy_utf8_to_clipboard(nullptr, "abc", env.make_ops()));
        CHECK_EQ(env.free_calls, 1);
        CHECK_EQ(env.empty_calls, 0);
        CHECK_EQ(env.set_data_calls, 0);
        CHECK_EQ(env.close_calls, 0);
    }

    // 4. EmptyClipboard failure: closes clipboard AND frees HGLOBAL.
    {
        MockClipboardEnv env{};
        env.fail_empty = true;
        CHECK(!copy_utf8_to_clipboard(nullptr, "abc", env.make_ops()));
        CHECK_EQ(env.free_calls, 1);
        CHECK_EQ(env.set_data_calls, 0);
        CHECK_EQ(env.close_calls, 1);
    }

    // 5. SetClipboardData failure: closes clipboard AND frees HGLOBAL (no leak).
    {
        MockClipboardEnv env{};
        env.fail_set_data = true;
        CHECK(!copy_utf8_to_clipboard(nullptr, "abc", env.make_ops()));
        CHECK_EQ(env.free_calls, 1);
        CHECK_EQ(env.close_calls, 1);
    }

    // 6. GlobalLock failure: frees HGLOBAL without opening clipboard.
    {
        MockClipboardEnv env{};
        env.fail_lock = true;
        CHECK(!copy_utf8_to_clipboard(nullptr, "abc", env.make_ops()));
        CHECK_EQ(env.free_calls, 1);
        CHECK_EQ(env.unlock_calls, 0);
        CHECK_EQ(env.open_calls, 0);
    }

    // 7. Invalid UTF-8: returns false before allocating or touching clipboard.
    {
        MockClipboardEnv env{};
        CHECK(!copy_utf8_to_clipboard(nullptr, "\xFF\xFE", env.make_ops()));
        CHECK_EQ(env.alloc_calls, 0);
        CHECK_EQ(env.open_calls, 0);
    }

    // 8. GlobalAlloc failure: returns false without locking, freeing, or opening clipboard.
    {
        MockClipboardEnv env{};
        env.fail_alloc = true;
        CHECK(!copy_utf8_to_clipboard(nullptr, "abc", env.make_ops()));
        CHECK_EQ(env.alloc_calls, 1);
        CHECK_EQ(env.lock_calls, 0);
        CHECK_EQ(env.open_calls, 0);
        CHECK_EQ(env.free_calls, 0);
    }

    // 9. Null ClipboardOps callback slot: returns false immediately with zero invocations.
    {
        MockClipboardEnv env{};
        ClipboardOps incomplete = env.make_ops();
        incomplete.close_clipboard = nullptr;
        CHECK(!copy_utf8_to_clipboard(nullptr, "abc", incomplete));
        CHECK_EQ(env.alloc_calls, 0);
        CHECK_EQ(env.open_calls, 0);
    }
}
