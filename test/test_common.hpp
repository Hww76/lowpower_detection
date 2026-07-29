/**
 * @file test_common.hpp
 * @brief 模块测试公共工具 — 轻量无依赖
 *
 * 使用方式:
 *   #include "test_common.hpp"
 *   TEST_ASSERT(condition, "message");
 *   int main() { ... TEST_REPORT(); }
 */

#ifndef LOW_POWER_TEST_COMMON_HPP
#define LOW_POWER_TEST_COMMON_HPP

#include <cstdio>
#include <cstdlib>
#include <string>
#include <chrono>
#include <iostream>

namespace lpd_test {

// ================================================================
// 简单断言宏
// ================================================================

inline int& pass_count()  { static int n = 0; return n; }
inline int& fail_count()  { static int n = 0; return n; }
inline int& total_count() { static int n = 0; return n; }

inline void test_assert(bool cond, const char* file, int line, const char* msg) {
    total_count()++;
    if (cond) {
        pass_count()++;
        printf("  [PASS] %s (%s:%d)\n", msg, file, line);
    } else {
        fail_count()++;
        fprintf(stderr, "  [FAIL] %s (%s:%d)\n", msg, file, line);
    }
}

#define TEST_ASSERT(cond, msg) \
    lpd_test::test_assert((cond), __FILE__, __LINE__, msg)

#define TEST_ASSERT_EQ(a, b, msg) \
    lpd_test::test_assert((a) == (b), __FILE__, __LINE__, (std::string(msg) + " (" + std::to_string(a) + " vs " + std::to_string(b) + ")").c_str())

#define TEST_SECTION(title) \
    printf("\n--- %s ---\n", title)

// ================================================================
// 测试报告
// ================================================================

inline void print_report() {
    int p = pass_count(), f = fail_count(), t = total_count();
    printf("\n========================================\n");
    printf("  Test Report: %d/%d passed", p, t);
    if (f > 0) {
        printf("  *** %d FAILED ***\n", f);
    } else {
        printf("  ALL PASSED\n");
    }
    printf("========================================\n");
}

#define TEST_REPORT() \
    lpd_test::print_report(); \
    return lpd_test::fail_count() > 0 ? 1 : 0

// ================================================================
// 计时工具
// ================================================================

struct Timer {
    using clock = std::chrono::high_resolution_clock;
    clock::time_point start = clock::now();
    double elapsed_ms() const {
        return std::chrono::duration<double, std::milli>(clock::now() - start).count();
    }
};

} // namespace lpd_test

#endif // LOW_POWER_TEST_COMMON_HPP
