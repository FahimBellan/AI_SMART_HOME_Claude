/**
 * @file test_framework.h
 * @brief Minimal dependency-free unit test helpers (C and C++).
 */
#ifndef DOMI_TEST_FRAMEWORK_H
#define DOMI_TEST_FRAMEWORK_H

#include <stdio.h>
#include <string.h>

static int g_tests_run = 0;
static int g_tests_failed = 0;
static int g_current_failed = 0;

#define CHECK(cond)                                                                    \
    do {                                                                               \
        if (!(cond)) {                                                                 \
            printf("    FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                 \
            g_current_failed = 1;                                                      \
        }                                                                              \
    } while (0)

#define CHECK_EQ(a, b)                                                                 \
    do {                                                                               \
        long long _a = (long long)(a), _b = (long long)(b);                            \
        if (_a != _b) {                                                                \
            printf("    FAIL %s:%d: %s == %s (%lld != %lld)\n", __FILE__, __LINE__,    \
                   #a, #b, _a, _b);                                                    \
            g_current_failed = 1;                                                      \
        }                                                                              \
    } while (0)

#define RUN_TEST(fn)                                                                   \
    do {                                                                               \
        g_current_failed = 0;                                                          \
        g_tests_run++;                                                                 \
        fn();                                                                          \
        if (g_current_failed) {                                                        \
            g_tests_failed++;                                                          \
            printf("[FAIL] %s\n", #fn);                                                \
        } else {                                                                       \
            printf("[ OK ] %s\n", #fn);                                                \
        }                                                                              \
    } while (0)

#define TEST_SUMMARY()                                                                 \
    (printf("\n%d tests, %d failed\n", g_tests_run, g_tests_failed), g_tests_failed ? 1 : 0)

#endif
