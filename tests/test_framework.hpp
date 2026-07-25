// ---------------------------------------------------------------------------
// tests/test_framework.hpp
//
// A minimal test framework, about 90 lines.
//
// Catch2 and GoogleTest are excellent and would be the right call on a team.
// For this project they are one more thing that has to build on a fresh
// machine, and everything they offer beyond "run these functions, report which
// failed, print useful diffs" is unused here. Same dependency-budget reasoning
// as the logger.
// ---------------------------------------------------------------------------
#pragma once

#include <cmath>
#include <cstdlib>
#include <exception>
#include <functional>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace testing {

struct TestCase {
    std::string           name;
    std::function<void()> fn;
};

inline std::vector<TestCase>& registry() {
    static std::vector<TestCase> tests;
    return tests;
}

struct Registrar {
    Registrar(const std::string& name, std::function<void()> fn) {
        registry().push_back(TestCase{name, std::move(fn)});
    }
};

/// Thrown by a failing assertion. Caught by the runner so one failure does not
/// abandon the remaining tests.
struct Failure : std::exception {
    std::string message;
    explicit Failure(std::string m) : message{std::move(m)} {}
    [[nodiscard]] const char* what() const noexcept override {
        return message.c_str();
    }
};

inline int run_all(const std::string& filter) {
    int passed = 0;
    int failed = 0;
    std::vector<std::string> failures;

    std::cout << "\n";

    for (const auto& t : registry()) {
        if (!filter.empty() && t.name.find(filter) == std::string::npos) {
            continue;
        }

        std::cout << "  " << std::left << std::setw(52) << t.name << std::flush;

        try {
            t.fn();
            std::cout << "\033[0;32mPASS\033[0m\n";
            ++passed;
        } catch (const Failure& f) {
            std::cout << "\033[0;31mFAIL\033[0m\n";
            std::cout << "        " << f.message << "\n";
            failures.push_back(t.name);
            ++failed;
        } catch (const std::exception& e) {
            std::cout << "\033[0;31mTHREW\033[0m\n";
            std::cout << "        unexpected exception: " << e.what() << "\n";
            failures.push_back(t.name);
            ++failed;
        }
    }

    std::cout << "\n  " << passed << " passed, " << failed << " failed\n";
    if (!failures.empty()) {
        std::cout << "\n  failing tests:\n";
        for (const auto& f : failures) {
            std::cout << "    - " << f << "\n";
        }
    }
    std::cout << "\n";

    return failed == 0 ? 0 : 1;
}

}  // namespace testing

// ---------------------------------------------------------------------------
// Macros
// ---------------------------------------------------------------------------
#define TEST_CONCAT_IMPL(a, b) a##b
#define TEST_CONCAT(a, b) TEST_CONCAT_IMPL(a, b)

#define TEST(name)                                                             \
    static void TEST_CONCAT(test_fn_, __LINE__)();                             \
    static const ::testing::Registrar TEST_CONCAT(test_reg_, __LINE__){        \
        name, TEST_CONCAT(test_fn_, __LINE__)};                                \
    static void TEST_CONCAT(test_fn_, __LINE__)()

#define FAIL_WITH(msg)                                                         \
    do {                                                                       \
        std::ostringstream _oss;                                               \
        _oss << msg << "\n        at " << __FILE__ << ":" << __LINE__;          \
        throw ::testing::Failure{_oss.str()};                                  \
    } while (false)

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            FAIL_WITH("expected: " #cond);                                     \
        }                                                                      \
    } while (false)

#define CHECK_EQ(a, b)                                                         \
    do {                                                                       \
        const auto _a = (a);                                                   \
        const auto _b = (b);                                                   \
        if (!(_a == _b)) {                                                     \
            FAIL_WITH("expected " #a " == " #b "\n        actual: " << _a       \
                      << " vs " << _b);                                        \
        }                                                                      \
    } while (false)

/// Floating-point comparison with an explicit tolerance. Never compare floats
/// with ==; the result depends on optimisation flags and instruction selection.
#define CHECK_NEAR(a, b, tol)                                                  \
    do {                                                                       \
        const double _a = static_cast<double>(a);                              \
        const double _b = static_cast<double>(b);                              \
        if (std::abs(_a - _b) > (tol)) {                                       \
            FAIL_WITH("expected " #a " ~= " #b " (tol " << (tol)               \
                      << ")\n        actual: " << _a << " vs " << _b);         \
        }                                                                      \
    } while (false)

#define CHECK_LT(a, b)                                                         \
    do {                                                                       \
        const auto _a = (a);                                                   \
        const auto _b = (b);                                                   \
        if (!(_a < _b)) {                                                      \
            FAIL_WITH("expected " #a " < " #b "\n        actual: " << _a        \
                      << " vs " << _b);                                        \
        }                                                                      \
    } while (false)

#define CHECK_GT(a, b)                                                         \
    do {                                                                       \
        const auto _a = (a);                                                   \
        const auto _b = (b);                                                   \
        if (!(_a > _b)) {                                                      \
            FAIL_WITH("expected " #a " > " #b "\n        actual: " << _a        \
                      << " vs " << _b);                                        \
        }                                                                      \
    } while (false)
