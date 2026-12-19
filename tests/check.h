/* ============================================================
 *  check.h -- what every test file includes: hxci's harness (hxtests.h,
 *  from ../hxci/include) and CHECK(cond, fmt, ...), an hxtests check that
 *  also says why. On a failure the expression is reported as HXCHECK
 *  reports it, followed by the message as a note; the condition is
 *  evaluated once. HXREQUIRE and friends work as usual.
 *
 *  The file that defines HXTESTS_IMPLEMENTATION (and HXTESTS_SUITE) does
 *  so before including this.
 *
 *  Public domain (CC0). No warranty.
 * ============================================================ */
#ifndef HXUI_TESTS_CHECK_H
#define HXUI_TESTS_CHECK_H

#include "hxtests.h"

#define CHECK(c, ...) do { \
        int check_ok_ = (c) ? 1 : 0; \
        HXTESTS_CHECK_(hxtests_check_(0, check_ok_, #c, __FILE__, __LINE__)); \
        if (!check_ok_) hxtests_note(__VA_ARGS__); \
    } while (0)

/* SETUP(cond, fmt, ...): a precondition rather than a check of its own (a window
   that opens, a file that reads): when it fails the test ends there, reported as
   HXREQUIRE reports it, with the message; when it holds it isn't counted. */
#define SETUP(c, ...) do { \
        if (!(c)) { \
            hxtests_note(__VA_ARGS__); \
            HXTESTS_REQUIRE_(hxtests_check_(1, 0, #c, __FILE__, __LINE__)); \
        } \
    } while (0)

/* For the tests that talk to a GPU driver: its own allocations aren't ours, so
   AddressSanitizer looks for leaks in the headless tests only. ASAN_OPTIONS
   still overrides it. Harmless in a build without ASan. */
#define HXUI_TESTS_NO_LEAK_CHECK \
    const char *__asan_default_options(void); \
    __attribute__((used)) const char *__asan_default_options(void) { return "detect_leaks=0"; }

#endif
