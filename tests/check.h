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

#include <stdio.h>
#include <stdlib.h>

/* The fonts the text checks measure, read whole: the first of `paths` (a NULL-ended
   list) that opens, looked for first in HXU_TEST_FONTS (a folder; on Windows the
   tests take a Windows path) by its file name. NULL if none does; *n its size. */
static inline void *test_font(size_t *n, const char *const *paths) {
    const char *dir = getenv("HXU_TEST_FONTS");
    for (int pass = dir && *dir ? 0 : 1; pass < 2; pass++)
        for (const char *const *p = paths; *p; p++) {
            char path[1024];
            const char *name = *p;
            for (const char *c = *p; *c; c++) if (*c == '/' || *c == '\\') name = c + 1;
            if (pass == 0) snprintf(path, sizeof path, "%s/%s", dir, name);
            else snprintf(path, sizeof path, "%s", *p);
            FILE *f = fopen(path, "rb");
            if (!f) continue;
            fseek(f, 0, SEEK_END);
            long sz = ftell(f);
            fseek(f, 0, SEEK_SET);
            void *data = sz > 0 ? malloc((size_t)sz) : NULL;
            *n = data ? fread(data, 1, (size_t)sz, f) : 0;
            fclose(f);
            if (data && *n == (size_t)sz) return data;
            free(data);
        }
    return NULL;
}
#define DEJAVU_SANS ((const char *const[]){ "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", NULL })
/* a second font, without the skull and crossbones: Liberation Sans, or Arial (its metrics' model) */
#define A_SECOND_FONT ((const char *const[]){ "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf", \
                                              "C:/Windows/Fonts/arial.ttf", NULL })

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
