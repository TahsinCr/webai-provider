[← Previous: 08 · Quick API Reference](api-reference.md) · [Documentation Map](README.md)

# 09 · Native Core Architecture

**WebAI Provider** is organized around a shared **C++20 engine exposing a strict C99 ABI (`libwebaiprovider`)** paired with thin, idiomatic, learn-once SDKs across **C / C++20**, **Python** (`webai-provider`), **Rust** (`webai-provider`), and **Node.js** (`webai-provider`), plus optional desktop **`browser-auth`** add-ons isolated behind `-DWP_BUILD_ADDONS`.

---

## Contents

- [Repository Layout](#repository-layout)
- [Core Design Rules](#core-design-rules)
- [Native Concurrency & Flow-Control Parity](#native-concurrency--flow-control-parity)
- [Native Engine & Language Bindings](#native-engine--language-bindings)
- [Multi-Language Publishing Targets](#multi-language-publishing-targets)

---

## Repository Layout

```text
webapi-provider/
├── pyproject.toml / setup.py     # Root Python core package (`webai-provider`) + `_core` C99 bridge
├── Cargo.toml                    # Root Rust workspace (`webai-provider`, `webai-provider-browser-auth`)
├── package.json / binding.gyp    # Root Node.js core package (`webai-provider`) + Node-API C99 addon
├── include/
│   └── webaiprovider/            # Pure C99 ABI (`abi.h`, `errors.h`, `types.h`, `transport.h`, `webaiprovider.h`, `browser_auth.h`) + C++20 RAII (`webaiprovider.hpp`)
├── src/
│   ├── audio/                    # PCM16/WAV normalization, S3 protobuf codec & 4 provider speech engines
│   ├── concurrency/              # CancelToken, SingleFlight, LatestCoordinator, KeyedLimiter, BoundedCache, Pipeline
│   ├── frames/                   # Bounded incremental SSE and UTF-16-counted JSPB decoders
│   ├── json/                     # Zero-copy `yyjson` document/builder facade (`JsonDoc`, `JsonBuilder`)
│   ├── providers/                # Native C++20 engines (`chatgpt`, `claude`, `gemini`, `grok` + factory)
│   ├── transport/                # Origin-scoped HTTP/2+TLS (`libcurl`), retry/rate-limit gating, WebSocket client
│   ├── sentinel/                 # C99 FNV-1a / Base64 / XOR / PoW solver & C++20 Sentinel VM
│   └── browser_auth.cpp          # Optional desktop SQLite/Keyring/DPAPI, CDP & interactive browser login (`-DWP_BUILD_ADDONS=OFF` on mobile)
├── bindings/
│   ├── python/
│   │   ├── webaiprovider/        # Thin Python sync/async OOP facade + EventBus + `_native.py` & C99 `_core.c`
│   │   ├── browser-auth/         # Optional `webaiprovider-browser-auth` CPython C99 extension (`login_interactive` included)
│   │   └── tests/                # Python interface, contract, typing, and opt-in live test suites
│   ├── rust/
│   │   ├── webaiprovider/        # Flat sync & runtime-agnostic async Rust SDK + AudioStream + SentinelRuntime + `sys` FFI
│   │   ├── browser-auth/         # Optional sync & async `webai-provider-browser-auth` Rust crate (`login_interactive`)
│   │   └── tests/                # Rust workspace integration tests (`integration.rs`)
│   └── nodejs/
│       ├── webaiprovider/        # Pure-C99 Node-API v8 binding (`wp_napi.c`, `index.js`, `models.js`, `errors.js`, `index.d.ts`)
│       ├── browser-auth/         # Optional `@webai-provider/browser-auth` Node-API package (`loginInteractive`)
│       └── tests/                # Node.js test suite (`webaiprovider.test.mjs`, `browser_auth.test.mjs`)
├── docs/
│   ├── en/                       # English multi-language guides (`01`..`09`)
│   └── tr/                       # Turkish multi-language guides (`01`..`09`)
├── benchmarks/                   # Modular pure-C99 native benchmarks (`wp_benchmarks`)
├── fixtures/                     # Language-agnostic JSON/SSE/JSPB/NDJSON/auth/sentinel contract vectors
├── cmake/                        # Shared compiler/sanitizer/dependency/cross-compile toolchains (`android-ndk`, `ios`)
└── tests/                        # C99 ABI (`test_c_abi.c`), C++20 (`test_cpp_core.cpp`, `test_transport.cpp`, `test_providers.cpp`), Addon (`test_browser_auth.cpp`), Sentinel (`test_sentinel.c`)
```

[Back to top](#contents)

---

## Core Design Rules

1. **C ABI never bends toward a single host runtime:** [include/webaiprovider/](../../include/webaiprovider/webaiprovider.h) uses opaque handles, `uint32_t struct_size` forward-compatibility fields, caller-provided allocator hooks (`wp_allocator_t`), callback-based cooperative cancellation (`wp_cancel_token_t`), and canonical `wp_<resource>_<action>` naming.
2. **Learn once, use natively in every language:** `client -> chats / models / projects / audio / research` and the exact domain error taxonomy (`RateLimited`, `ChatRateLimit`, `PromptTooLong`, `AccountPaused`, etc.) stay aligned across C99, C++20, Python, Rust, Node.js, and future mobile targets (Swift / Kotlin).
3. **Python stays a pure, zero-duplication API facade:** [`bindings/python/webaiprovider/`](../../bindings/python/webaiprovider/__init__.py) preserves its full public OOP API, typed exceptions, and `flowevent`-backed `EventBus` / `AsyncEventBus`, delegating every network, protocol, Sentinel VM, audio/speech, research, and attachment operation directly to `_core` via `_native.py` (with zero pure-Python HTTP/protocol fallback). `EventBus` remains strictly in Python; C++, Rust, and Node.js stay event-bus-free.
4. **Add-on isolation for mobile and server builds:** Local desktop browser SQLite, keyring, and DPAPI code stays outside `libwebaiprovider` inside [`src/browser_auth.cpp`](../../src/browser_auth.cpp) behind [`browser_auth.h`](../../include/webaiprovider/browser_auth.h). Configuring CMake with `-DWP_BUILD_ADDONS=OFF` omits SQLite and desktop dependencies completely while mobile apps (`WKWebView` / Android `WebView`) pass session cookies straight into `wp_account_create()`.
5. **Single shared network engine:** Loopback Chrome DevTools Protocol (CDP) WebSocket extraction reuses core's `wp_ws_*` transport (`libcurl`) rather than pulling a duplicate async runtime or WebSocket stack into add-ons.

[Back to top](#contents)

---

## Native Concurrency & Flow-Control Parity

Concurrency primitives (`BoundedCache`, `KeyedLimiter`, `SingleFlight`, `LatestCoordinator`, `Pipeline`) live directly in native C++ (`src/concurrency/`), while Python retains only `flowevent` (`EventBus`/`AsyncEventBus`) and lightweight stdlib helpers (`flowcoord`, `flowpipeline`, and `orjson` removed):

| Python Primitive | C++20 Module (`src/`) | Role |
| :--- | :--- | :--- |
| `AsyncSingleFlight` | `concurrency/single_flight.hpp` | Deduplicated in-flight calls |
| `AsyncLatestTaskCoordinator` | `concurrency/latest_coordinator.hpp` | Latest-wins generation lease |
| `AsyncKeyedConcurrencyLimiter` | `concurrency/keyed_limiter.hpp` | Per-key RAII concurrency cap |
| `BoundedCache` | `concurrency/bounded_cache.hpp` | Bounded O(1) LRU + TTL cache |
| `Pipeline` / `AsyncPipeline` | `concurrency/pipeline.hpp` | Cancel-checked stage runner |
| `StateMachine` | `state_machine.hpp` / `.cpp` | Client & operation FSM |

#### Preserved Concurrency Guarantees

- **`AsyncSingleFlight` (`concurrency/single_flight.hpp`):** Coalesces overlapping same-key operations (such as model catalog refreshes); cancelling one waiter unblocks only that waiter and cancels the shared flight only when zero active waiters remain.
- **`AsyncLatestTaskCoordinator` (`concurrency/latest_coordinator.hpp`):** Monotonic generation lease automatically cancels superseded work on rapid key switches.
- **`AsyncKeyedConcurrencyLimiter` (`concurrency/keyed_limiter.hpp`):** Bounded per-key concurrency with RAII permits and automatic idle bucket eviction.
- **`BoundedCache` (`concurrency/bounded_cache.hpp`):** O(1) LRU eviction bounded by entry count, byte budget, and monotonic TTL.
- **`Pipeline` / `AsyncPipeline` (`concurrency/pipeline.hpp`):** Cooperative cancel-checked sequential stage execution with short-circuit `wp_error_t` propagation.
- **`StateMachine` (`state_machine.hpp` / `.cpp`):** Enforces client lifecycle and operation state transitions consistently across sync and async paths.

[Back to top](#contents)

---

## Native Engine & Language Bindings

- **C99 & C++20 Core (`src/`):** Houses the non-blocking **A2 reactor** (`src/async/reactor.cpp`), unified operation engine (`src/operation.cpp` with observer replay and `CURLPAUSE_RECV` backpressure), atomic credential store (`src/store.cpp`, `0o600` + `O_NOFOLLOW`), Markdown/details extractors (`src/details.cpp`), `libcurl` HTTP/2+TLS (`CURLSH*` pooling, origin/path/Host/SSRF DNS-pinning policy, per-transport cooldowns, `wp_ws_*` WebSockets), `yyjson`, bounded LZ4 codecs, zero-copy/low-allocation SSE & UTF-16 JSPB decoders, the C99 Sentinel solver & C++20 Sentinel VM, audio normalization + S3/Realtime/Whisper/LiveKit speech engines (`src/audio/`), and native provider engines (`chatgpt`, `claude`, `gemini`, `grok` + factory). Cross-compilation presets cover `cmake/toolchains/android-ndk.cmake` and `cmake/toolchains/ios.cmake`.
- **CPython Bridge ([`bindings/python/webaiprovider/_core.c`](../../bindings/python/webaiprovider/_core.c)):** Exposes `webaiprovider._core` over `webaiprovider.h` including `PyReactorType`, `PyStoreType`, `PyOperationType`, 30 `Client.*_async` entrypoints, and `AudioStream.*_async`. `_async_reactor.py` binds the A2 reactor onto `asyncio` (`loop.add_reader` / `add_writer`) with zero extra OS threads per request, while sync `WebAIProvider` runs directly on the caller thread without loading `asyncio`.
- **Rust SDK ([`bindings/rust/webaiprovider/`](../../bindings/rust/webaiprovider/lib.rs)):** Zero-external-crate workspace bundling `webaiprovider::sys` FFI with `Clone + Send + Sync` handles, unified `WebAIProvider<P>` / `AsyncWebAIProvider<P>` over sealed capability marker traits, static typed provider models, standalone `EventBus`, C99-backed `store` & `operation`, shared C A2 `Reactor` (`Reactor::shared()`), `Audio` / `AsyncAudio`, and `SentinelRuntime`.
- **Node.js SDK ([`bindings/nodejs/webaiprovider/`](../../bindings/nodejs/webaiprovider/wp_napi.c)):** Pure-C99 Node-API v8 binding implementing a per-`napi_env` native **libuv A2 external reactor** (`uv_poll_init_socket` + `uv_timer_t` + unref'd `uv_async_t` with `HandleScope`/`CallbackScope` microtask checkpoints and zero extra OS threads per HTTP request). Exposes unified `WebAIProvider<P>` + concrete subclasses (no public `Client`), static typed provider models, standalone `EventBus` (`ErrorPolicy`), C99-backed `store` (`0o600` + `O_NOFOLLOW`), `Audio` (with C99 `inspect()`), `SentinelRuntime`, and strict TypeScript types (`index.d.ts`, `events.d.ts`, `providers/*.d.ts`).
- **Desktop Add-ons (`browser-auth`):** Built over `libwebaiprovider_browser_auth` (`WP_BUILD_ADDONS=ON`) for Chromium `Local State` + Firefox `profiles.ini` discovery, isolated SQLite snapshot extraction (`v10`/`v11`/DPAPI decryption), CDP WebSocket extraction, and interactive browser login (`login_interactive`) across C, Python, Rust, and Node.js.

[Back to top](#contents)

---

## Multi-Language Publishing Targets

- **Python (`PyPI`):** Root `pyproject.toml` + `setup.py` builds `webai-provider` (including optional `_core` and Sentinel `_native` extensions); `bindings/python/browser-auth/` packages `webaiprovider-browser-auth` (used on PyPI alongside the `webai-provider[browser-auth]` extra).
- **Rust (`crates.io`):** Root `Cargo.toml` workspace publishes `webai-provider` (exposing `webaiprovider` + bundled `sys` FFI) and `webai-provider-browser-auth` (`bindings/rust/{webaiprovider,browser-auth}`).
- **Node.js (`npm`):** Root `package.json` + `binding.gyp` packages `webai-provider`; `bindings/nodejs/browser-auth/` packages `@webai-provider/browser-auth`.

[Back to top](#contents)

---

[← Previous: 08 · Quick API Reference](api-reference.md) · [Documentation Map](README.md)
