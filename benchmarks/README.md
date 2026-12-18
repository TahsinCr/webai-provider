# Native C99 Benchmarks & Invariant Suite

The offline benchmark suite is implemented in modular pure C99 against the `libwebaiprovider` C ABI (`benchmarks/`), with zero Python or `pyperf` dependencies:

- `bench_common.h` / `bench_common.c` — Portable monotonic clock, mutex/thread helpers, tracked `wp_allocator_t` byte/leak telemetry, string builder, and always-on `WP_CHECK` invariant macro.
- `bench_core.c` — `frames`, `compression`, `sentinel`, and `auth` benchmarks & bounds/security checks.
- `bench_transport.c` — `transport` buffered/streaming benchmarks + origin/path-traversal/forged-Host/size-limit checks.
- `bench_providers.c` — `providers` (`ChatGPT`, `Claude`, `Gemini`, `Grok`, cached models, abort, 429) benchmarks & checks.
- `bench_concurrency.c` — 4-thread parallel client streaming & `CancelToken` tree checks.
- `bench_browser_auth.c` — Optional addon SQLite extraction benchmark (`WP_BUILD_ADDONS=ON`).
- `main.c` — CLI, registry, percentile statistics (`P50`, `P95`, `P99`, `Ops/s`, `MiB/s`), and JSON exporter.

## Build and Run

```sh
cmake --preset release
cmake --build --preset release --target wp_benchmarks
./build/release/wp_benchmarks
```

Common options:

```sh
# List all benchmark cases
./build/release/wp_benchmarks --list

# Quick verification + smoke timing (also registered in CTest under ASan+UBSan and Release)
./build/release/wp_benchmarks --quick

# Strict invariant & leak verification pass only
./build/release/wp_benchmarks --verify-only

# Filter cases and export JSON report for baseline comparisons
./build/release/wp_benchmarks --filter providers --iterations 50 --json /tmp/wp_bench_providers.json
```

## Node.js chat iterator

On Linux with the matching core, Node headers and system libraries installed, run both modes from the repository root.

```sh
export WP_CORE_LIB_DIR="$PWD/build/release"
sh bindings/nodejs/tests/run-stream-fixture.sh --baseline
sh bindings/nodejs/tests/run-stream-fixture.sh
```

Each run compiles a temporary addon with the SDK bridge and a synthetic producer. The baseline disables the reader window in a disposable JS copy. The test pauses after the first of 50,000 events of 512 bytes each for 700 ms, forces GC and reports the heap delta. It checks sequence numbers and reports total process CPU time. This measures the V8 heap, excluding native allocations and thread stacks. Repeat both modes on an idle machine. The bounded suite also tests blocked producers, cancellation, close, worker shutdown, ordered error delivery and a synthetic batch transcription.

The synthetic duplex case writes 40,000 events and emits 43 more on finish. It compares heap after finish and before replay in legacy mode with synchronous callback delivery. CPU samples cover opening, writing and finishing. They exclude replay. Both cases check every sequence number. The callback must not retain payloads for the heap comparison to be meaningful.

## Node.js operation benchmark

Run `node --expose-gc benchmarks/bench_sdk.mjs` from the repository root with a built Node addon. A mock feeds four interleaved output parts and synthetic metadata. The script reports median process CPU time for twelve 10,000-event sends per batch over seven batches after two warmups. It also reports the change in retained JavaScript heap after dropping 10,000 unsent drafts while keeping one chat alive. The last measurement pauses a 50,000-event stream after reading 49,000 entries and reports the retained JavaScript heap delta. Repeat under comparable load. These diagnostics have no timing thresholds.

## Suites

| Suite | Coverage & Strong Invariant Checks |
| --- | --- |
| `frames` | 2,000 split SSE frames (`11 B` chunks), 2,000 JSPB ASCII & UTF-16 surrogate emoji frames (`13 B` chunks), plus bounded oversized-line/frame rejection. |
| `compression` | 64 KiB LZ4 compress/decompress roundtrip, byte-for-byte `memcmp` identity, and `WP_ERR_BUFFER_TOO_SMALL` max-output enforcement. |
| `sentinel` | 1,000 UTF-8 FNV-1a hashes (`seed-🚀` golden vector check) and Sentinel PoW solver (`00` difficulty). |
| `auth` | Cookie policy validation across all 4 providers, missing-cookie & CRLF injection rejection, and deterministic SHA-256 fingerprint verification. |
| `transport` | 16 KiB & 8 MiB buffered transfers and 4,000-chunk streaming through `wp_transport_t`, plus cross-origin rejection, private-IP SSRF guard, and `max_response_bytes` enforcement. |
| `providers` | End-to-end streaming through `ChatGPT`, `Claude`, `Gemini`, and `Grok` native engines, cached `wp_models_list`, mid-stream callback abort (`WP_ERR_CANCELLED`), and HTTP 429 `retry_after_ms` propagation. |
| `concurrency` | 4 OS worker threads sharing one `wp_runtime_t` running parallel client streams, plus 128-child `wp_cancel_token_t` tree atomic cancellation and zero-leak assertion. |
| `browser_auth` | Optional addon SQLite cookie extraction (500-row Firefox DB) and `WP_ERR_PROFILE_NOT_FOUND` verification when `WP_BUILD_ADDONS=ON`. |
