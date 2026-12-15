#ifndef WEBAIPROVIDER_BENCH_COMMON_H
#define WEBAIPROVIDER_BENCH_COMMON_H

#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "webaiprovider/webaiprovider.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <pthread.h>
#endif

/* Always-on invariant macro (active even in Release builds with -DNDEBUG). */
#define WP_CHECK(cond, msg)                                                              \
    do {                                                                                 \
        if (!(cond)) {                                                                   \
            fprintf(stderr, "\n[INVARIANT FAILED] %s:%d: %s (%s)\n", __FILE__, __LINE__, \
                    (msg), #cond);                                                       \
            return 1;                                                                    \
        }                                                                                \
    } while (0)

typedef struct bench_mutex {
#if defined(_WIN32)
    CRITICAL_SECTION cs;
#else
    pthread_mutex_t mu;
#endif
} bench_mutex_t;

typedef struct bench_alloc_stats {
    bench_mutex_t lock;
    uint64_t allocations;
    uint64_t reallocs;
    uint64_t frees;
    size_t live_bytes;
    size_t peak_bytes;
} bench_alloc_stats_t;

typedef struct bench_context {
    bench_alloc_stats_t alloc_stats;
    wp_allocator_t alloc;
    size_t bytes_per_iter;
} bench_context_t;

typedef int (*bench_fn_t)(bench_context_t *ctx, int verify_only);

typedef struct bench_case {
    const char *name;
    const char *suite;
    int default_warmup;
    int default_iters;
    int quick_iters;
    bench_fn_t run;
} bench_case_t;

typedef struct bench_str_builder {
    char *data;
    size_t len;
    size_t cap;
} bench_str_builder_t;

double bench_now_ns(void);

void bench_alloc_stats_init(bench_alloc_stats_t *s);
void bench_alloc_stats_destroy(bench_alloc_stats_t *s);
void bench_alloc_stats_reset(bench_alloc_stats_t *s);
wp_allocator_t bench_make_allocator(bench_alloc_stats_t *stats);

wp_str_view_t bench_sv(const char *s);
int bench_sv_contains(wp_str_view_t v, const char *needle);
void bench_free_heap_buf(void *ctx, void *ptr);

int bench_sb_append_n(bench_str_builder_t *sb, const char *s, size_t n);
int bench_sb_append(bench_str_builder_t *sb, const char *s);

const bench_case_t *bench_core_cases(size_t *out_count);
const bench_case_t *bench_transport_cases(size_t *out_count);
const bench_case_t *bench_provider_cases(size_t *out_count);
const bench_case_t *bench_concurrency_cases(size_t *out_count);
#if defined(WP_HAS_BROWSER_AUTH)
const bench_case_t *bench_browser_auth_cases(size_t *out_count);
#endif

#endif /* WEBAIPROVIDER_BENCH_COMMON_H */
