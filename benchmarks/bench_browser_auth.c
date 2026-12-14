#include "bench_common.h"
#include "webaiprovider/browser_auth.h"

#include <sqlite3.h>
#include <string.h>

#if !defined(_WIN32)
#include <unistd.h>
#endif

static int bench_browser_auth_sqlite_500(bench_context_t *ctx, int verify_only) {
    char db_path[256];
    sqlite3 *db = NULL;
    int i;
    wp_error_t err;
    wp_browser_cookie_list_t cookies;

    WP_CHECK(wp_browser_auth_abi_version() == 1u, "browser_auth abi version mismatch");
#if defined(_WIN32)
    snprintf(db_path, sizeof(db_path), "wp_bench_cookies_%lu.sqlite", (unsigned long)GetCurrentProcessId());
#else
    snprintf(db_path, sizeof(db_path), "/tmp/wp_bench_cookies_%ld.sqlite", (long)getpid());
#endif
    remove(db_path);
    WP_CHECK(sqlite3_open(db_path, &db) == SQLITE_OK, "sqlite3_open failed");
    WP_CHECK(
        sqlite3_exec(
            db,
            "CREATE TABLE moz_cookies(name TEXT, value TEXT, host TEXT, path TEXT, expiry INTEGER, isSecure INTEGER);",
            NULL,
            NULL,
            NULL
        ) == SQLITE_OK,
        "create moz_cookies failed"
    );
    WP_CHECK(sqlite3_exec(db, "BEGIN;", NULL, NULL, NULL) == SQLITE_OK, "sqlite begin failed");
    for (i = 0; i < 499; ++i) {
        char sql[256];
        snprintf(
            sql,
            sizeof(sql),
            "INSERT INTO moz_cookies VALUES('noise_%d','v%d','.other%d.org','/',1893456000,1);",
            i,
            i,
            i % 10
        );
        WP_CHECK(sqlite3_exec(db, sql, NULL, NULL, NULL) == SQLITE_OK, "insert noise cookie failed");
    }
    WP_CHECK(
        sqlite3_exec(
            db,
            "INSERT INTO moz_cookies VALUES('sessionKey','sk-bench-ff','.claude.ai','/',1893456000,1);",
            NULL,
            NULL,
            NULL
        ) == SQLITE_OK,
        "insert target cookie failed"
    );
    WP_CHECK(sqlite3_exec(db, "COMMIT;", NULL, NULL, NULL) == SQLITE_OK, "sqlite commit failed");
    sqlite3_close(db);

    wp_error_init(&err);
    memset(&cookies, 0, sizeof(cookies));
    WP_CHECK(
        wp_browser_extract_cookies_from_profile(
            WP_PROVIDER_CLAUDE, bench_sv("firefox"), bench_sv(db_path), bench_sv(""), &ctx->alloc, &cookies, &err
        ) == WP_OK,
        "wp_browser_extract_cookies_from_profile failed"
    );
    WP_CHECK(
        cookies.count == 1 && strncmp(cookies.items[0].value.data, "sk-bench-ff", cookies.items[0].value.len) == 0,
        "expected extracted Claude sessionKey"
    );
    wp_browser_cookie_list_free(&cookies);

    if (verify_only) {
        wp_browser_cookie_list_t empty = {NULL, 0, NULL, NULL};
        WP_CHECK(
            wp_browser_extract_cookies_from_profile(
                WP_PROVIDER_CLAUDE,
                bench_sv("firefox"),
                bench_sv("/tmp/does-not-exist-wp-bench-profile"),
                bench_sv(""),
                &ctx->alloc,
                &empty,
                &err
            ) == WP_ERR_PROFILE_NOT_FOUND,
            "missing profile path must return WP_ERR_PROFILE_NOT_FOUND"
        );
        wp_browser_cookie_list_free(&empty);
    }

    wp_error_reset(&err);
    remove(db_path);
    return 0;
}

static const bench_case_t kBrowserAuthCases[] = {
    {"browser_auth.firefox_sqlite_500", "browser_auth", 1, 10, 2, bench_browser_auth_sqlite_500}
};

const bench_case_t *bench_browser_auth_cases(size_t *out_count) {
    *out_count = sizeof(kBrowserAuthCases) / sizeof(kBrowserAuthCases[0]);
    return kBrowserAuthCases;
}
