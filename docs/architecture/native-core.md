# Native Multi-Language Core Architecture (`webai-provider`)

This document defines the multi-language architecture transforming `webai-provider` from a Python-only package into a shared **C++20 core + strict C99 ABI engine** with idiomatic, learn-once SDKs across **C, C++20, Python, Rust, and future Mobile (Swift / Kotlin) targets**.

---

## 1. Repository Layout

```text
webapi-provider/
├── include/
│   ├── webaiprovider/            # Pure C99 ABI (abi.h, errors.h, types.h, transport.h, webaiprovider.h) + C++20 RAII (webaiprovider.hpp)
│   └── webaiprovider_addons/     # Optional add-on C99 ABIs (browser_auth.h)
├── src/
│   ├── core/                     # C++20 engine + C99 Sentinel PoW (`libwebaiprovider`)
│   │   ├── concurrency/          # CancelToken, SingleFlight, LatestCoordinator, KeyedLimiter, BoundedCache, Pipeline
│   │   ├── frames/               # Bounded incremental SSE and UTF-16-counted JSPB decoders
│   │   ├── json/                 # Zero-copy `yyjson` document/builder facade (`JsonDoc`, `JsonBuilder`)
│   │   ├── providers/            # Native C++20 engines (`chatgpt`, `claude`, `gemini`, `grok` + factory)
│   │   ├── transport/            # Origin-scoped HTTP/2+TLS (`libcurl`), retry/rate-limit gating, WebSocket client
│   │   └── sentinel/             # Zero-dependency C99 FNV-1a / Base64 / XOR / PoW solver
│   └── addons/browser_auth/      # Optional desktop browser cookie extraction C ABI (`-DWP_BUILD_ADDONS=OFF` on mobile)
├── bindings/
│   ├── python/webaiprovider/     # 100% compatible Python API + EventBus + C99 `_core.c` & `_native_bridge.py`
│   └── rust/                     # `webaiprovider-sys` + idiomatic `webaiprovider` Cargo workspace
├── addons/browser-auth/          # Per-language optional add-on packages (`python/`, `rust/`, ...)
├── fixtures/                     # Language-agnostic JSON/SSE/JSPB/NDJSON/auth/sentinel contract replay vectors
├── cmake/                        # Shared compiler/sanitizer/cross-compile toolchains
└── tests/native/                 # C99 ABI (`test_c_abi.c`), C++20 (`test_cpp_core.cpp`, `test_transport.cpp`, `test_providers.cpp`), Sentinel (`test_sentinel.c`)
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

- **Phase 1 (Completed):** Multi-language repo layout (`git mv`), full C99 ABI & C++20 headers, CMake ASan/UBSan + Release presets, core concurrency/state/timing/cookie-policy/SHA-256 fingerprint/SSE/JSPB primitives, Sentinel C99 library migration, golden `fixtures/`, C99/C++20/Python fixture parity tests, and Rust `webaiprovider-sys` + `webaiprovider` FFI crate.
- **Phase 2 (Completed):** Native lightweight transport, JSON, and compression engine inside `src/core/` (`libcurl` + optional `lexiforest/curl-impersonate` + OpenSSL/BoringSSL, `yyjson`, bounded `lz4`, `curl_multi_poll` + `curl_multi_wakeup` cancellation, shared `CURLSH*` pooling, origin/path/Host/SSRF DNS-pinning security policy, per-transport rate-limit gating, native `curl_ws_*` WebSocket client, and `cmake/toolchains/{android-ndk,ios}.cmake`), verified end-to-end against loopback HTTP & RFC 6455 WebSocket servers under ASan+UBSan, Release, Rust, and Python suites.
- **Phase 3 (Completed):** Migrated all four providers (`chatgpt`, `claude`, `gemini`, `grok`) cleanly into `src/core/providers/` (`ChatGPTProviderEngine`, `ClaudeProviderEngine`, `GeminiProviderEngine`, `GrokProviderEngine` + `factory.cpp`), wired into C99 `wp_chats_*` / `wp_models_list` / `wp_projects_list_page` / `wp_audio_limits` / `wp_research_cancel`, C++20 `wp::Client::{chats,models,projects,audio,research}()`, and Rust `Client::{chats,models,projects,audio,research}()`, validated against shared `fixtures/providers/*` stream replay vectors and embedded loopback HTTP servers across C++20, C99, Rust, and Python.
- **Phase 4 (Completed):** Compiled pure-C99 CPython bridge extension [`bindings/python/webaiprovider/_core.c`](../../bindings/python/webaiprovider/_core.c) (`webaiprovider._core`) over `webaiprovider.h` (with GIL release around blocking core/transport calls, reference-counted `Runtime`/`Account`/`Client`/`CancelToken`/`SseDecoder`/`JspbDecoder` handles, structured `CoreError` -> domain exception translation in `_native_bridge.py`, and zero-change pure-Python fallback), accelerating SSE decoding, UTF-16 JSPB framing, `Retry-After` parsing, and validated cookie session fingerprinting while preserving all public Python APIs, types, and `EventBus` behavior intact.
- **Phase 5:** Implement `src/addons/browser_auth/` (`rookie` offline cookie decryption + core `libcurl` CDP WebSocket) behind `browser_auth.h`, package `addons/browser-auth/{python,rust}`, and wire `siopechat-backend` (Rust) + Desktop/Mobile GUIs.
