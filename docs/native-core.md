# Native Multi-Language Core Architecture (`webai-provider`)

This document defines the multi-language architecture transforming `webai-provider` from a Python-only package into a shared **C++20 core + strict C99 ABI engine** with idiomatic, learn-once SDKs across **C, C++20, Python, Rust, and future Mobile (Swift / Kotlin) targets**.

---

## 1. Repository Layout

```text
webapi-provider/
├── pyproject.toml / setup.py     # Root Python core package (`webai-provider`) + `_core` C99 bridge
├── Cargo.toml                    # Root Rust workspace (`webaiprovider`, `browser-auth`)
├── package.json / binding.gyp    # Root Node.js core package (`webaiprovider`) + Node-API C99 addon
├── include/
│   └── webaiprovider/            # Pure C99 ABI (`abi.h`, `errors.h`, `types.h`, `transport.h`, `webaiprovider.h`, `browser_auth.h`) + C++20 RAII (`webaiprovider.hpp`)
├── src/
│   ├── core/                     # C++20 engine + C99 Sentinel PoW (`libwebaiprovider`)
│   │   ├── concurrency/          # CancelToken, SingleFlight, LatestCoordinator, KeyedLimiter, BoundedCache, Pipeline
│   │   ├── frames/               # Bounded incremental SSE and UTF-16-counted JSPB decoders
│   │   ├── json/                 # Zero-copy `yyjson` document/builder facade (`JsonDoc`, `JsonBuilder`)
│   │   ├── providers/            # Native C++20 engines (`chatgpt`, `claude`, `gemini`, `grok` + factory)
│   │   ├── transport/            # Origin-scoped HTTP/2+TLS (`libcurl`), retry/rate-limit gating, WebSocket client
│   │   └── sentinel/             # Zero-dependency C99 FNV-1a / Base64 / XOR / PoW solver
│   └── browser_auth/             # Optional desktop SQLite/Keyring/DPAPI + CDP cookie extraction (`-DWP_BUILD_ADDONS=OFF` on mobile)
├── bindings/
│   ├── python/
│   │   ├── webaiprovider/        # Python API + EventBus + C99 `_core.c` & `_native_bridge.py`
│   │   └── browser-auth/         # Optional `webaiprovider-browser-auth` CPython C99 extension (flat layout)
│   ├── rust/
│   │   ├── webaiprovider/        # Flat idiomatic sync & runtime-agnostic async Rust SDK + bundled `sys` FFI (`lib.rs`, `sys.rs`, `build.rs`, `error.rs`, `client.rs`, `async_client.rs`, `stream.rs`)
│   │   ├── browser-auth/         # Optional sync & async `webaiprovider-browser-auth` Rust crate (`lib.rs`, `sys.rs`)
│   │   └── tests/                # Rust workspace integration tests (`integration.rs`)
│   └── nodejs/
│       ├── webaiprovider/        # Node-API C99 binding (`wp_napi.c`, `index.js`, `errors.js`, `index.d.ts`)
│       ├── browser-auth/         # Optional `@webaiprovider/browser-auth` Node-API package (`wp_napi.c`, `index.js`)
│       └── tests/                # Node.js test suite (`webaiprovider.test.mjs`, `browser_auth.test.mjs`)
├── fixtures/                     # Language-agnostic JSON/SSE/JSPB/NDJSON/auth/sentinel contract replay vectors
├── cmake/                        # Shared compiler/sanitizer/cross-compile toolchains
└── tests/                        # C99 ABI (`test_c_abi.c`), C++20 (`test_cpp_core.cpp`, `test_transport.cpp`, `test_providers.cpp`), Addon (`test_browser_auth.cpp`), Sentinel (`test_sentinel.c`)
```

---

## 2. Sharp Design Rules

1. **C ABI never bends toward Python:** `include/webaiprovider/*.h` uses opaque handles, `uint32_t struct_size` forward-compatibility fields, caller allocator hooks, callback-based cancellation (`wp_cancel_token_t`), and canonical `wp_<resource>_<action>` naming.
2. **Learn once, use natively in every language:** `client -> chats / models / projects / audio / research` and the exact domain error taxonomy (`RateLimited`, `ChatRateLimit`, `PromptTooLong`, `AccountPaused`, etc.) stay identical from C99 through C++20, Python, Rust, Swift, and Kotlin.
3. **Python stays 100% compatible + faster:** Existing [`bindings/python/webaiprovider/`](../../bindings/python/webaiprovider/__init__.py) contracts, exceptions, and `EventBus` ergonomics stay intact as a thin adapter layer over C ABI primitives. `EventBus` stays strictly in Python; C++/Rust core stays event-bus-free.
4. **Add-on isolation for Mobile:** Local browser SQLite/Keychain/DPAPI extraction is excluded from core. Desktop builds opt into `browser_auth`; mobile apps pass cookies from `WKWebView` / `Android WebView` directly into `wp_account_create()`.
5. **Single shared network engine:** CDP WebSocket debugging uses core's HTTP/WebSocket transport (`libcurl`) rather than pulling a duplicate async runtime/WebSocket stack into add-ons.

---

## 3. Native Concurrency Parity (`flowcoord` / `flowpipeline`)

| Python Primitive | Native C++20 Module (`src/core/`) | Preserved Guarantee |
| :--- | :--- | :--- |
| `AsyncSingleFlight` | `concurrency/single_flight.hpp` | Coalesces concurrent same-key operations; cancelling one waiter unblocks only that waiter and cancels the shared flight only when zero active waiters remain |
| `AsyncLatestTaskCoordinator` | `concurrency/latest_coordinator.hpp` | Monotonic generation lease automatically cancels superseded work on rapid key switches |
| `AsyncKeyedConcurrencyLimiter` | `concurrency/keyed_limiter.hpp` | Bounded per-key concurrency with RAII permits and automatic idle bucket eviction |
| `BoundedCache` | `concurrency/bounded_cache.hpp` | O(1) LRU eviction bounded by both entry count, byte budget, and monotonic TTL |
| `Pipeline` / `AsyncPipeline` | `concurrency/pipeline.hpp` | Cooperative cancel-checked sequential stage execution with short-circuit `wp_error_t` propagation |
| `StateMachine` | `state_machine.hpp` / `.cpp` | Exact 7-state client lifecycle and operation state transition enforcement |

---

## 4. Phased Delivery Roadmap

- **Phase 1 (Completed):** Multi-language repo layout (`git mv`), full C99 ABI & C++20 headers, CMake ASan/UBSan + Release presets, core concurrency/state/timing/cookie-policy/SHA-256 fingerprint/SSE/JSPB primitives, Sentinel C99 library migration, golden `fixtures/`, C99/C++20/Python fixture parity tests, and Rust `webaiprovider` FFI + idiomatic SDK crate.
- **Phase 2 (Completed):** Native lightweight transport, JSON, and compression engine inside `src/core/` (`libcurl` + optional `lexiforest/curl-impersonate` + OpenSSL/BoringSSL, `yyjson`, bounded `lz4`, `curl_multi_poll` + `curl_multi_wakeup` cancellation, shared `CURLSH*` pooling, origin/path/Host/SSRF DNS-pinning security policy, per-transport rate-limit gating, native `curl_ws_*` WebSocket client, and `cmake/toolchains/{android-ndk,ios}.cmake`), verified end-to-end against loopback HTTP & RFC 6455 WebSocket servers under ASan+UBSan, Release, Rust, and Python suites.
- **Phase 3 (Completed):** Migrated all four providers (`chatgpt`, `claude`, `gemini`, `grok`) cleanly into `src/core/providers/` (`ChatGPTProviderEngine`, `ClaudeProviderEngine`, `GeminiProviderEngine`, `GrokProviderEngine` + `factory.cpp`), wired into C99 `wp_chats_*` / `wp_models_list` / `wp_projects_list_page` / `wp_audio_limits` / `wp_research_cancel`, C++20 `wp::Client::{chats,models,projects,audio,research}()`, and Rust `Client::{chats,models,projects,audio,research}()`, validated against shared `fixtures/providers/*` stream replay vectors and embedded loopback HTTP servers across C++20, C99, Rust, and Python.
- **Phase 4 (Completed):** Compiled pure-C99 CPython bridge extension [`bindings/python/webaiprovider/_core.c`](../../bindings/python/webaiprovider/_core.c) (`webaiprovider._core`) over `webaiprovider.h` (with GIL release around blocking core/transport calls, reference-counted `Runtime`/`Account`/`Client`/`CancelToken`/`SseDecoder`/`JspbDecoder` handles, structured `CoreError` -> domain exception translation in `_native_bridge.py`, and zero-change pure-Python fallback), accelerating SSE decoding, UTF-16 JSPB framing, `Retry-After` parsing, and validated cookie session fingerprinting while preserving all public Python APIs, types, and `EventBus` behavior intact.
- **Phase 5 (Completed):** Implemented native C++20 `browser_auth` module [`src/browser_auth/browser_auth.cpp`](../../src/browser_auth/browser_auth.cpp) behind [`browser_auth.h`](../../include/webaiprovider/browser_auth.h) (Chromium `Local State` + Firefox `profiles.ini` discovery, `0700` SQLite snapshot extraction, Chromium `v10`/`v11`/DPAPI cookie decryption, and loopback Chrome DevTools Protocol cookie extraction over core's `libcurl` WebSocket client with `-DWP_BUILD_ADDONS=OFF` mobile isolation), flattened crate/package directories with root `Cargo.toml` and `package.json`/`binding.gyp`, and completed full **Rust** (both sync `Client` and zero-dependency runtime-agnostic `AsyncClient` / `ChatStream` + async `browser-auth`), **Node.js (Node-API)**, and **Python** SDKs + per-language `bindings/{python,rust,nodejs}/browser-auth/` packages.

## 5. Multi-Language Publishing Targets

- **Python (PyPI):** Root `pyproject.toml` + `setup.py` builds `webai-provider` (with optional `_core` and Sentinel `_native` C extensions); `bindings/python/browser-auth/` publishes `webaiprovider-browser-auth`.
- **Rust (crates.io):** Root `Cargo.toml` workspace publishes `webaiprovider` (with bundled `sys` FFI) and `webaiprovider-browser-auth` (`bindings/rust/{webaiprovider,browser-auth}`).
- **Node.js (npm):** Root `package.json` + `binding.gyp` publishes `webaiprovider`; `bindings/nodejs/browser-auth/` publishes `@webaiprovider/browser-auth`.
