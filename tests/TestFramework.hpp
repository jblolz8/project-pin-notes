#pragma once

#include <functional>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace pin_notes::test {

struct TestFailure {
    std::string file;
    int line = 0;
    std::string message;
};

struct TestContext {
    std::vector<TestFailure> failures;
};

struct TestCase {
    std::string suite;
    std::string name;
    std::function<void(TestContext&)> fn;
    std::string skip_reason{};
};

inline std::vector<TestCase>& registry() {
    static std::vector<TestCase> cases;
    return cases;
}

struct TestRegistrar {
    TestRegistrar(std::string_view suite,
                  std::string_view name,
                  std::function<void(TestContext&)> fn,
                  std::string_view skip_reason = {}) {
        registry().push_back(TestCase{std::string(suite), std::string(name), std::move(fn),
                                      std::string(skip_reason)});
    }
};

template <typename T>
std::string to_debug_string(const T& value) {
    if constexpr (std::is_same_v<T, bool>) {
        return value ? "true" : "false";
    } else if constexpr (std::is_same_v<T, std::string> || std::is_same_v<T, std::string_view>) {
        return std::string("\"") + std::string(value) + "\"";
    } else if constexpr (std::is_enum_v<T>) {
        return std::to_string(static_cast<long long>(value));
    } else {
        std::ostringstream oss;
        oss << value;
        return oss.str();
    }
}

inline void record_failure(TestContext& ctx, const char* file, int line, std::string msg) {
    ctx.failures.push_back(TestFailure{file, line, std::move(msg)});
}

}  // namespace pin_notes::test

#define PIN_TEST_CONCAT_IMPL(a, b) a##b
#define PIN_TEST_CONCAT(a, b) PIN_TEST_CONCAT_IMPL(a, b)

#define TEST(suite_name, test_name)                                                               \
    static void PIN_TEST_CONCAT(pin_test_fn_, __LINE__)(::pin_notes::test::TestContext& _ctx);    \
    static const ::pin_notes::test::TestRegistrar PIN_TEST_CONCAT(pin_test_reg_, __LINE__)(       \
        #suite_name, #test_name, &PIN_TEST_CONCAT(pin_test_fn_, __LINE__));                       \
    static void PIN_TEST_CONCAT(pin_test_fn_, __LINE__)(::pin_notes::test::TestContext& _ctx)

#define TEST_SKIPPED(suite_name, test_name, skip_reason)                                          \
    static void PIN_TEST_CONCAT(pin_test_fn_, __LINE__)(::pin_notes::test::TestContext& _ctx);    \
    static const ::pin_notes::test::TestRegistrar PIN_TEST_CONCAT(pin_test_reg_, __LINE__)(       \
        #suite_name, #test_name, &PIN_TEST_CONCAT(pin_test_fn_, __LINE__), (skip_reason));        \
    static void PIN_TEST_CONCAT(pin_test_fn_, __LINE__)(::pin_notes::test::TestContext& _ctx)

#define CHECK(expr)                                                                               \
    do {                                                                                          \
        if (!(expr)) {                                                                            \
            ::pin_notes::test::record_failure(_ctx, __FILE__, __LINE__,                           \
                                              std::string("CHECK failed: ") + #expr);             \
        }                                                                                         \
    } while (false)

#define CHECK_EQ(actual, expected)                                                                \
    do {                                                                                          \
        const auto& _actual_val = (actual);                                                       \
        const auto& _expected_val = (expected);                                                   \
        if (!(_actual_val == _expected_val)) {                                                    \
            ::pin_notes::test::record_failure(                                                    \
                _ctx, __FILE__, __LINE__,                                                         \
                std::string("CHECK_EQ failed: ") + #actual + " == " + #expected + " (actual: " +  \
                    ::pin_notes::test::to_debug_string(_actual_val) + ", expected: " +            \
                    ::pin_notes::test::to_debug_string(_expected_val) + ")");                     \
        }                                                                                         \
    } while (false)

#define REQUIRE(expr)                                                                             \
    do {                                                                                          \
        if (!(expr)) {                                                                            \
            ::pin_notes::test::record_failure(_ctx, __FILE__, __LINE__,                           \
                                              std::string("REQUIRE failed: ") + #expr);           \
            return;                                                                               \
        }                                                                                         \
    } while (false)
