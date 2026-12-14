#include "bench_common.h"

#include <string.h>

typedef struct bench_result {
    const char *name;
    const char *suite;
    int iterations;
    double min_us;
    double p50_us;
    double p95_us;
    double p99_us;
    double mean_us;
    double ops_per_sec;
    double mib_per_sec;
    uint64_t allocations;
    uint64_t frees;
    size_t peak_bytes;
    size_t leaked_bytes;
    int passed;
} bench_result_t;

static int cmp_double(const void *a, const void *b) {
    double da = *(const double *)a;
    double db = *(const double *)b;
    if (da < db) return -1;
    if (da > db) return 1;
    return 0;
}

static double percentile_sorted(const double *sorted, int n, double p) {
    double rank;
    int lo;
    int hi;
    double frac;
    if (n <= 0) return 0.0;
    if (n == 1) return sorted[0];
    rank = p * (double)(n - 1);
    lo = (int)rank;
    hi = lo + 1;
    if (hi >= n) return sorted[n - 1];
    frac = rank - (double)lo;
    return sorted[lo] * (1.0 - frac) + sorted[hi] * frac;
}

static int write_json_report(const char *path, const bench_result_t *results, size_t count) {
    FILE *fp = fopen(path, "wb");
    size_t i;
    if (fp == NULL) {
        fprintf(stderr, "Failed to open JSON output path: %s\n", path);
        return 1;
    }
    fprintf(fp, "{\n");
    fprintf(fp, "  \"version\": \"%s\",\n", wp_version_string());
    fprintf(fp, "  \"abi_version\": %u,\n", wp_abi_version());
    fprintf(fp, "  \"cases\": [\n");
    for (i = 0; i < count; ++i) {
        const bench_result_t *r = &results[i];
        fprintf(fp, "    {\n");
        fprintf(fp, "      \"name\": \"%s\",\n", r->name);
        fprintf(fp, "      \"suite\": \"%s\",\n", r->suite);
        fprintf(fp, "      \"iterations\": %d,\n", r->iterations);
        fprintf(fp, "      \"min_us\": %.3f,\n", r->min_us);
        fprintf(fp, "      \"p50_us\": %.3f,\n", r->p50_us);
        fprintf(fp, "      \"p95_us\": %.3f,\n", r->p95_us);
        fprintf(fp, "      \"p99_us\": %.3f,\n", r->p99_us);
        fprintf(fp, "      \"mean_us\": %.3f,\n", r->mean_us);
        fprintf(fp, "      \"ops_per_sec\": %.2f,\n", r->ops_per_sec);
        fprintf(fp, "      \"mib_per_sec\": %.2f,\n", r->mib_per_sec);
        fprintf(fp, "      \"allocations\": %llu,\n", (unsigned long long)r->allocations);
        fprintf(fp, "      \"frees\": %llu,\n", (unsigned long long)r->frees);
        fprintf(fp, "      \"peak_bytes\": %llu,\n", (unsigned long long)r->peak_bytes);
        fprintf(fp, "      \"leaked_bytes\": %llu,\n", (unsigned long long)r->leaked_bytes);
        fprintf(fp, "      \"passed\": %s\n", r->passed ? "true" : "false");
        fprintf(fp, "    }%s\n", (i + 1u < count) ? "," : "");
    }
    fprintf(fp, "  ]\n");
    fprintf(fp, "}\n");
    fclose(fp);
    return 0;
}

static void print_usage(const char *argv0) {
    printf("Usage: %s [options]\n", argv0);
    printf("  --list              List available native C99 benchmark cases\n");
    printf("  --filter <substr>   Run only cases whose name matches <substr>\n");
    printf("  --iterations <N>    Override measured iteration count per case\n");
    printf("  --quick             Run minimal quick verification iterations (CI/CTest mode)\n");
    printf("  --verify-only       Run 1 iteration with strict security/bound invariant checks only\n");
    printf("  --json <path>       Write structured JSON benchmark report\n");
    printf("  -h, --help          Show this help\n");
}

typedef struct case_group {
    const bench_case_t *cases;
    size_t count;
} case_group_t;

static size_t collect_cases(const bench_case_t **out, size_t max_cases) {
    case_group_t groups[5];
    size_t n_groups = 0;
    size_t total = 0;
    size_t g;
    size_t i;

    groups[n_groups].cases = bench_core_cases(&groups[n_groups].count);
    n_groups += 1;
    groups[n_groups].cases = bench_transport_cases(&groups[n_groups].count);
    n_groups += 1;
    groups[n_groups].cases = bench_provider_cases(&groups[n_groups].count);
    n_groups += 1;
    groups[n_groups].cases = bench_concurrency_cases(&groups[n_groups].count);
    n_groups += 1;
#if defined(WP_HAS_BROWSER_AUTH)
    groups[n_groups].cases = bench_browser_auth_cases(&groups[n_groups].count);
    n_groups += 1;
#endif

    for (g = 0; g < n_groups; ++g) {
        for (i = 0; i < groups[g].count && total < max_cases; ++i) {
            out[total++] = &groups[g].cases[i];
        }
    }
    return total;
}

int main(int argc, char **argv) {
    const bench_case_t *all_cases[64];
    const size_t n_cases = collect_cases(all_cases, 64u);
    const char *filter = NULL;
    const char *json_path = NULL;
    int list_only = 0;
    int quick_mode = 0;
    int verify_only = 0;
    int override_iters = 0;
    bench_result_t *results;
    size_t ran_count = 0;
    int any_failed = 0;
    size_t idx;
    int a;

    for (a = 1; a < argc; ++a) {
        if (strcmp(argv[a], "--list") == 0) {
            list_only = 1;
        } else if (strcmp(argv[a], "--quick") == 0) {
            quick_mode = 1;
        } else if (strcmp(argv[a], "--verify-only") == 0) {
            verify_only = 1;
        } else if (strcmp(argv[a], "--filter") == 0 && a + 1 < argc) {
            filter = argv[++a];
        } else if (strcmp(argv[a], "--iterations") == 0 && a + 1 < argc) {
            override_iters = atoi(argv[++a]);
            if (override_iters <= 0) {
                fprintf(stderr, "Invalid --iterations value\n");
                return 2;
            }
        } else if (strcmp(argv[a], "--json") == 0 && a + 1 < argc) {
            json_path = argv[++a];
        } else if (strcmp(argv[a], "-h") == 0 || strcmp(argv[a], "--help") == 0) {
            print_usage(argv[0]);
            return 0;
        } else {
            fprintf(stderr, "Unknown argument: %s\n", argv[a]);
            print_usage(argv[0]);
            return 2;
        }
    }

    if (list_only) {
        for (idx = 0; idx < n_cases; ++idx) {
            if (filter == NULL || strstr(all_cases[idx]->name, filter) != NULL) {
                printf("%s (%s)\n", all_cases[idx]->name, all_cases[idx]->suite);
            }
        }
        return 0;
    }

    results = (bench_result_t *)calloc(n_cases, sizeof(bench_result_t));
    if (results == NULL) {
        return 2;
    }

    printf("libwebaiprovider %s (ABI 0x%x) native C99 benchmark & invariant suite\n",
           wp_version_string(), wp_abi_version());
    printf("%-34s %5s %10s %10s %10s %10s %9s %9s %s\n",
           "Benchmark", "Iters", "P50 (us)", "P95 (us)", "P99 (us)", "Ops/s", "MiB/s", "Peak KiB", "Check");
    printf("------------------------------------------------------------------------------------------------------------\n");

    for (idx = 0; idx < n_cases; ++idx) {
        const bench_case_t *c = all_cases[idx];
        bench_context_t ctx;
        int warmup;
        int iters;
        double *samples;
        int i;
        double sum_us = 0.0;
        double min_us = 0.0;
        double p50_us = 0.0;
        double p95_us = 0.0;
        double p99_us = 0.0;
        double mean_us = 0.0;
        double ops_s = 0.0;
        double mib_s = 0.0;
        int case_ok = 1;
        bench_result_t r;

        if (filter != NULL && strstr(c->name, filter) == NULL) {
            continue;
        }

        warmup = (quick_mode || verify_only) ? 1 : c->default_warmup;
        iters = verify_only
                    ? 1
                    : (override_iters > 0 ? override_iters : (quick_mode ? c->quick_iters : c->default_iters));
        samples = (double *)calloc((size_t)iters, sizeof(double));
        if (samples == NULL) {
            free(results);
            return 2;
        }

        bench_alloc_stats_init(&ctx.alloc_stats);
        ctx.alloc = bench_make_allocator(&ctx.alloc_stats);
        ctx.bytes_per_iter = 0;

        if (c->run(&ctx, 1) != 0) {
            case_ok = 0;
        }
        if (ctx.alloc_stats.live_bytes != 0 || ctx.alloc_stats.allocations != ctx.alloc_stats.frees) {
            fprintf(stderr, "[LEAK] %s verification pass leaked %zu bytes (allocs=%llu frees=%llu)\n",
                    c->name, ctx.alloc_stats.live_bytes,
                    (unsigned long long)ctx.alloc_stats.allocations,
                    (unsigned long long)ctx.alloc_stats.frees);
            case_ok = 0;
        }

        if (case_ok && !verify_only) {
            for (i = 0; i < warmup; ++i) {
                if (c->run(&ctx, 0) != 0) {
                    case_ok = 0;
                    break;
                }
            }
            bench_alloc_stats_reset(&ctx.alloc_stats);
            for (i = 0; i < iters && case_ok; ++i) {
                double t0 = bench_now_ns();
                if (c->run(&ctx, 0) != 0) {
                    case_ok = 0;
                    break;
                }
                samples[i] = (bench_now_ns() - t0) / 1000.0;
                sum_us += samples[i];
            }
            if (ctx.alloc_stats.live_bytes != 0 || ctx.alloc_stats.allocations != ctx.alloc_stats.frees) {
                fprintf(stderr, "[LEAK] %s timed run leaked %zu bytes (allocs=%llu frees=%llu)\n",
                        c->name, ctx.alloc_stats.live_bytes,
                        (unsigned long long)ctx.alloc_stats.allocations,
                        (unsigned long long)ctx.alloc_stats.frees);
                case_ok = 0;
            }
        }

        if (case_ok && !verify_only) {
            qsort(samples, (size_t)iters, sizeof(double), cmp_double);
            min_us = samples[0];
            p50_us = percentile_sorted(samples, iters, 0.50);
            p95_us = percentile_sorted(samples, iters, 0.95);
            p99_us = percentile_sorted(samples, iters, 0.99);
            mean_us = sum_us / (double)iters;
            if (mean_us > 0.0) {
                ops_s = 1e6 / mean_us;
                if (ctx.bytes_per_iter > 0) {
                    mib_s = ((double)ctx.bytes_per_iter * ops_s) / (1024.0 * 1024.0);
                }
            }
        }

        memset(&r, 0, sizeof(r));
        r.name = c->name;
        r.suite = c->suite;
        r.iterations = iters;
        r.min_us = min_us;
        r.p50_us = p50_us;
        r.p95_us = p95_us;
        r.p99_us = p99_us;
        r.mean_us = mean_us;
        r.ops_per_sec = ops_s;
        r.mib_per_sec = mib_s;
        r.allocations = ctx.alloc_stats.allocations;
        r.frees = ctx.alloc_stats.frees;
        r.peak_bytes = ctx.alloc_stats.peak_bytes;
        r.leaked_bytes = ctx.alloc_stats.live_bytes;
        r.passed = case_ok;
        results[ran_count++] = r;

        printf("%-34s %5d %10.1f %10.1f %10.1f %10.1f %9.1f %9.1f %s\n",
               r.name, r.iterations, r.p50_us, r.p95_us, r.p99_us, r.ops_per_sec,
               r.mib_per_sec, (double)r.peak_bytes / 1024.0, r.passed ? "PASS" : "FAIL");

        if (!r.passed) {
            any_failed = 1;
        }
        bench_alloc_stats_destroy(&ctx.alloc_stats);
        free(samples);
    }

    if (ran_count == 0) {
        fprintf(stderr, "No benchmarks matched filter: %s\n", filter ? filter : "(none)");
        free(results);
        return 2;
    }

    if (json_path != NULL && write_json_report(json_path, results, ran_count) != 0) {
        free(results);
        return 1;
    }

    free(results);
    return any_failed ? 1 : 0;
}
