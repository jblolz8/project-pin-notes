#include "TestFramework.hpp"

#include <exception>
#include <iostream>
#include <string>
#include <string_view>

int main(int argc, char** argv) {
    std::string filter;
    for (int i = 1; i < argc; ++i) {
        std::string_view arg = argv[i];
        if (arg == "--filter" && i + 1 < argc) {
            filter = argv[++i];
        } else {
            std::cerr << "Unknown argument: " << arg << "\n";
            return 2;
        }
    }

    std::size_t matched = 0;
    std::size_t passed = 0;
    std::size_t skipped = 0;
    std::size_t failed = 0;

    for (const auto& tc : pin_notes::test::registry()) {
        const std::string full_name = tc.suite + "." + tc.name;
        if (!filter.empty() && full_name.find(filter) == std::string::npos) {
            continue;
        }

        ++matched;
        if (!tc.skip_reason.empty()) {
            ++skipped;
            std::cout << "[SKIP] " << full_name << " (" << tc.skip_reason << ")\n";
            continue;
        }
        pin_notes::test::TestContext ctx;
        try {
            tc.fn(ctx);
        } catch (const std::exception& ex) {
            pin_notes::test::record_failure(ctx, __FILE__, __LINE__,
                                            std::string("Unhandled exception: ") + ex.what());
        } catch (...) {
            pin_notes::test::record_failure(ctx, __FILE__, __LINE__, "Unhandled unknown exception");
        }

        if (ctx.failures.empty()) {
            ++passed;
        } else {
            ++failed;
            std::cerr << "[FAIL] " << full_name << "\n";
            for (const auto& f : ctx.failures) {
                std::cerr << "  " << f.file << ":" << f.line << ": " << f.message << "\n";
            }
        }
    }

    if (matched == 0) {
        std::cerr << "No tests matched filter \"" << filter << "\"\n";
        return 1;
    }

    if (skipped > 0) {
        std::cout << "Ran " << matched << " test(s): " << passed << " passed, " << skipped
                  << " skipped, " << failed << " failed.\n";
    } else {
        std::cout << "Ran " << matched << " test(s): " << passed << " passed, " << failed
                  << " failed.\n";
    }
    return failed == 0 ? 0 : 1;
}
