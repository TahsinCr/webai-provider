#include "bench_common.h"

#include <string.h>
#include <time.h>

#define BENCH_ALLOC_MAGIC ((size_t)0x57504245u)

typedef struct alloc_hdr {
    size_t size;
    size_t magic;
} alloc_hdr_t;

double bench_now_ns(void) {
#if defined(_WIN32)
    static LARGE_INTEGER freq;
    static int init = 0;
    LARGE_INTEGER counter;
    if (!init) {
        QueryPerformanceFrequency(&freq);
        init = 1;
    }
    QueryPerformanceCounter(&counter);
    return ((double)counter.QuadPart * 1e9) / (double)freq.QuadPart;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e9 + (double)ts.tv_nsec;
#endif
}

static void mutex_init(bench_mutex_t *m) {
#if defined(_WIN32)
    InitializeCriticalSection(&m->cs);
#else
    pthread_mutex_init(&m->mu, NULL);
#endif
}

static void mutex_destroy(bench_mutex_t *m) {
#if defined(_WIN32)
    DeleteCriticalSection(&m->cs);
#else
    pthread_mutex_destroy(&m->mu);
#endif
}

static void mutex_lock(bench_mutex_t *m) {
#if defined(_WIN32)
    EnterCriticalSection(&m->cs);
#else
    pthread_mutex_lock(&m->mu);
#endif
}

static void mutex_unlock(bench_mutex_t *m) {
#if defined(_WIN32)
    LeaveCriticalSection(&m->cs);
#else
    pthread_mutex_unlock(&m->mu);
#endif
}

void bench_alloc_stats_init(bench_alloc_stats_t *s) {
    memset(s, 0, sizeof(*s));
    mutex_init(&s->lock);
}

void bench_alloc_stats_destroy(bench_alloc_stats_t *s) {
    mutex_destroy(&s->lock);
}

void bench_alloc_stats_reset(bench_alloc_stats_t *s) {
    mutex_lock(&s->lock);
    s->allocations = 0;
    s->reallocs = 0;
    s->frees = 0;
    s->live_bytes = 0;
    s->peak_bytes = 0;
    mutex_unlock(&s->lock);
}

static void *tracked_alloc(void *ctx, size_t size) {
    bench_alloc_stats_t *s = (bench_alloc_stats_t *)ctx;
    alloc_hdr_t *hdr = (alloc_hdr_t *)malloc(sizeof(alloc_hdr_t) + size);
    if (hdr == NULL) {
        return NULL;
    }
    hdr->size = size;
    hdr->magic = BENCH_ALLOC_MAGIC;
    mutex_lock(&s->lock);
    s->allocations += 1;
    s->live_bytes += size;
    if (s->live_bytes > s->peak_bytes) {
        s->peak_bytes = s->live_bytes;
    }
    mutex_unlock(&s->lock);
    return (void *)(hdr + 1);
}

static void *tracked_realloc(void *ctx, void *ptr, size_t size) {
    bench_alloc_stats_t *s = (bench_alloc_stats_t *)ctx;
    alloc_hdr_t *old_hdr;
    alloc_hdr_t *new_hdr;
    size_t old_size;
    if (ptr == NULL) {
        return tracked_alloc(ctx, size);
    }
    old_hdr = ((alloc_hdr_t *)ptr) - 1;
    if (old_hdr->magic != BENCH_ALLOC_MAGIC) {
        abort();
    }
    old_size = old_hdr->size;
    new_hdr = (alloc_hdr_t *)realloc(old_hdr, sizeof(alloc_hdr_t) + size);
    if (new_hdr == NULL) {
        return NULL;
    }
    new_hdr->size = size;
    new_hdr->magic = BENCH_ALLOC_MAGIC;
    mutex_lock(&s->lock);
    s->reallocs += 1;
    if (size >= old_size) {
        s->live_bytes += (size - old_size);
    } else {
        s->live_bytes -= (old_size - size);
    }
    if (s->live_bytes > s->peak_bytes) {
        s->peak_bytes = s->live_bytes;
    }
    mutex_unlock(&s->lock);
    return (void *)(new_hdr + 1);
}

static void tracked_free(void *ctx, void *ptr) {
    bench_alloc_stats_t *s = (bench_alloc_stats_t *)ctx;
    alloc_hdr_t *hdr;
    size_t sz;
    if (ptr == NULL) {
        return;
    }
    hdr = ((alloc_hdr_t *)ptr) - 1;
    if (hdr->magic != BENCH_ALLOC_MAGIC) {
        abort();
    }
    hdr->magic = 0;
    sz = hdr->size;
    mutex_lock(&s->lock);
    s->frees += 1;
    s->live_bytes -= sz;
    mutex_unlock(&s->lock);
    free(hdr);
}

wp_allocator_t bench_make_allocator(bench_alloc_stats_t *stats) {
    wp_allocator_t alloc;
    alloc.struct_size = (uint32_t)sizeof(wp_allocator_t);
    alloc.ctx = stats;
    alloc.alloc = tracked_alloc;
    alloc.realloc_fn = tracked_realloc;
    alloc.free_fn = tracked_free;
    return alloc;
}

wp_str_view_t bench_sv(const char *s) {
    wp_str_view_t out;
    out.data = s;
    out.len = s != NULL ? strlen(s) : 0u;
    return out;
}

int bench_sv_contains(wp_str_view_t v, const char *needle) {
    size_t nlen = strlen(needle);
    size_t i;
    if (v.data == NULL || v.len < nlen) {
        return 0;
    }
    for (i = 0; i + nlen <= v.len; ++i) {
        if (memcmp(v.data + i, needle, nlen) == 0) {
            return 1;
        }
    }
    return 0;
}

void bench_free_heap_buf(void *ctx, void *ptr) {
    (void)ctx;
    free(ptr);
}

int bench_sb_append_n(bench_str_builder_t *sb, const char *s, size_t n) {
    if (sb->len + n + 1u > sb->cap) {
        size_t next = sb->cap ? sb->cap * 2u : 4096u;
        char *grown;
        while (next < sb->len + n + 1u) {
            next *= 2u;
        }
        grown = (char *)realloc(sb->data, next);
        if (grown == NULL) {
            return -1;
        }
        sb->data = grown;
        sb->cap = next;
    }
    memcpy(sb->data + sb->len, s, n);
    sb->len += n;
    sb->data[sb->len] = '\0';
    return 0;
}

int bench_sb_append(bench_str_builder_t *sb, const char *s) {
    return bench_sb_append_n(sb, s, strlen(s));
}
