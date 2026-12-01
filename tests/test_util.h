/* test_util.h - minimal assertion helpers for terminal tests */
#ifndef SQ_TEST_UTIL_H
#define SQ_TEST_UTIL_H

#include <stdio.h>

static int g_checks = 0, g_failures = 0;

#define CHECK(cond) do { \
    g_checks++; \
    if (!(cond)) { g_failures++; \
        fprintf(stderr, "  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); } \
} while (0)

#define RUN(fn) do { int before = g_failures; fn(); \
    printf("%-48s %s\n", #fn, g_failures == before ? "PASS" : "FAIL"); } while (0)

#define REPORT() (printf("%d checks, %d failures\n", g_checks, g_failures), \
                  g_failures ? 1 : 0)

#endif
