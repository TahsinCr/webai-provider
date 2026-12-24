[![CI][ci-shield]][ci-url]
[![Native C99 / C++20][native-shield]][arch-docs]
[![Rust 2021][rust-shield]][rust-url]
[![Python 3.10+][python-shield]][python-url]
[![Node.js 18+][node-shield]][node-url]
[![Cargo][cargo-shield]][cargo-url]
[![PyPI][pypi-shield]][pypi-url]
[![npm][npm-shield]][npm-url]
[![TypeScript Types][ts-shield]][npm-url]
[![GPL-3.0-only][license-shield]][license]
[![Sponsor][sponsor-shield]][sponsor-url]

**English** | [Türkçe][readme-tr] | [Русский][readme-ru]

# WebAI Provider

[Repository][repository] · [Changelog][changelog] · [Latest release][releases] · [Documentation][docs] · [Architecture][arch-docs] · [GPL-3.0 License][license]

**One shared native core (`libwebaiprovider`) for ChatGPT, Claude, Gemini, and Grok web sessions across C/C++20, Python, Rust, and Node.js.**

Stop re-implementing fragile web protocols per language. WebAI Provider pairs a high-performance **C++20 / C99 ABI native engine** with idiomatic, consistent SDKs for **C/C++20**, **Python** (async & blocking), **Rust** (sync & runtime-agnostic async), and **Node.js** (N-API v8 + TypeScript), plus optional desktop **`browser-auth`** add-ons for local cookie and CDP extraction.

> **Scope note:** WebAI Provider is an independent client library for web AI chat sessions. Available models, features, and usage limits depend on your web AI subscription and account tier. ChatGPT and Claude requests consume from their unified account usage quotas, whereas Gemini maintains a separate web quota. Provider websites and private web protocols can change without notice. This project is not affiliated with OpenAI, Anthropic, Google, or xAI.

[Packages & SDKs][packages] · [Install & Build][install] · [Quick Start][quick-start] · [Architecture][architecture] · [Security][security] · [Development][development] · [Dependencies][dependencies]

---

## Packages & SDKs

All four language targets share the same `libwebaiprovider` C99 ABI and C++20 core. Desktop **browser-auth** add-ons are packaged separately so mobile and server builds (`WP_BUILD_ADDONS=OFF`) have zero desktop browser or cookie-database dependencies.

| Language | Core Package | Desktop `browser-auth` Add-on | Runtime / Standard |
| --- | --- | --- | --- |
| **C / C++20** | `libwebaiprovider` *(CMake static/shared)* | `libwebaiprovider_browser_auth` | C99 ABI / C++20 |
| **Python** | [`webai-provider`][pypi-url] *(PyPI)* | [`webaiprovider-browser-auth`][pypi-auth-url] *(PyPI)* | Python 3.10+ (sync & `asyncio`) |
| **Rust** | [`webai-provider`][cargo-url] *(crates.io)* | [`webai-provider-browser-auth`][cargo-auth-url] | Rust 2021 (sync & runtime-agnostic async) |
| **Node.js** | [`webai-provider`][npm-url] *(npm)* | [`@webai-provider/browser-auth`][npm-auth-url] | Node.js 18+ (N-API v8 + TypeScript) |

> **[English documentation][docs]** · **[Türkçe belgeler][docs-tr]** — installation guides, streaming, models, projects, [tools & deep research][tools-docs], [audio & speech-to-text][audio-docs], and the full multi-language API reference for **C, Python, Rust, and Node.js**.

---

> **Observed ChatGPT live audio limits (2026-12-22, 16 kHz mono PCM16 real speech):** A `4.50 MiB` burst (`147.46s`) accepted pushes (`230` partials) but failed on `finish` at `29.18s` with `WP_ERR_TRANSCRIPTION` (`302`); a `35.00s` real-time paced utterance succeeded with a final transcript (`30s` is client config guidance, not a hard cutoff); session TTL is hard server-side at `~300s` (`session.expires_at_ms` `+299.85s`) with no proactive idle expiry event — calling `finish` after expiry fails with `WP_ERR_TRANSCRIPTION` (`"Dictation session ... was not found."`).

## Install & Build

### 1. C / C++20 (CMake)

```bash
cmake --preset release
cmake --build --preset release

# Exclude optional desktop browser-auth addons for Android/iOS or server builds:
cmake -B build/mobile -DWP_BUILD_ADDONS=OFF -DWP_BUILD_BENCHMARKS=OFF -DWP_BUILD_TESTS=OFF
```

### 2. Python

```bash
pip install webai-provider
# Optional native desktop browser profile & cookie extraction add-on:
pip install "webai-provider[browser-auth]"
```

### 3. Rust

```bash
cargo add webai-provider
# Optional desktop browser cookie & CDP extraction crate:
cargo add webai-provider-browser-auth
```

### 4. Node.js

Ships with prebuilt N-API binaries for `linux-x64`, `linux-arm64`, `darwin-arm64`, `darwin-x64`, and `win32-x64` (with automatic CMake source fallback):

```bash
npm install webai-provider
# Optional desktop browser cookie & CDP extraction add-on:
npm install @webai-provider/browser-auth
```

---

## Quick Start

> All **browser-auth** examples below read cookies from your **system default browser and default profile** when browser/profile arguments are omitted or empty. Call `list_profiles` / `Account.listProfiles` to inspect detected profiles and pass an explicit `browser` (e.g. `"chrome"`, `"firefox"`, `"edge"`, `"brave"`) and/or `profile` ID to target another profile. On headless servers, mobile (`WP_BUILD_ADDONS=OFF`), or when disk decryption is blocked (such as Windows `v20` App-Bound Encryption), use `from_login`, `from_cdp`, `from_store`, or direct `from_cookies`.

### C (`C99 ABI`)

```c
#include <stdio.h>
#include "webaiprovider/webaiprovider.h"
#include "webaiprovider/browser_auth.h"

static int on_event(const wp_stream_event_t *ev, void *userdata) {
    (void)userdata;
    if (ev->kind == WP_EVENT_OUTPUT_DELTA && ev->text.data != NULL) {
        fwrite(ev->text.data, 1, ev->text.len, stdout);
        fflush(stdout);
    }
    return 0; /* 0 = continue; non-zero = abort (WP_ERR_CANCELLED) */
}

int main(void) {
    wp_error_t err;
    wp_error_init(&err);

    wp_runtime_options_t rt_opts;
    wp_runtime_options_init(&rt_opts);
    wp_runtime_t *rt = NULL;
    wp_runtime_create(&rt_opts, &rt, &err);

    /* Optional: inspect detected profiles (items[i].browser, items[i].id, items[i].name) */
    wp_browser_profile_list_t profiles = {0};
    wp_browser_list_profiles(WP_STR_LIT(""), NULL, &profiles, &err);
    wp_browser_profile_list_free(&profiles);

    /* Empty browser/profile selects your OS default browser & profile; pass e.g.
       WP_STR_LIT("firefox"), WP_STR_LIT("default-release") to pick a specific one. */
    wp_account_t *acc = NULL;
    wp_browser_account_from_browser(
        rt, WP_PROVIDER_CHATGPT, WP_STR_LIT(""), WP_STR_LIT(""), NULL, &acc, &err);

    wp_client_options_t cli_opts;
    wp_client_options_init(&cli_opts);
    wp_client_t *client = NULL;
    wp_client_create(rt, acc, &cli_opts, &client, &err);
    wp_client_open(client, &err);

    wp_chat_send_options_t send_opts;
    wp_chat_send_options_init(&send_opts);
    send_opts.prompt = WP_STR_LIT("Hello!");
    wp_timing_snapshot_t timing = {.struct_size = sizeof(timing)};
    wp_chats_send_stream(client, &send_opts, on_event, NULL, &timing, &err);

    wp_client_close(client, &err);
    wp_client_destroy(client);
    wp_account_destroy(acc);
    wp_runtime_destroy(rt);
    wp_error_reset(&err);
    return 0;
}
```

### Python (`AsyncWebAIProvider` & `WebAIProvider`)

```python
import asyncio
from webaiprovider import AsyncChatGPTWebAIProvider, OutputDelta, WebAIAccount, WebAIProviderType


async def main() -> None:
    # Optional: list detected browser profiles; omit args to use the OS default browser & profile
    _profiles = WebAIAccount.list_profiles()
    account = WebAIAccount.from_browser(WebAIProviderType.CHATGPT)
    # Or target a specific browser/profile:
    # account = WebAIAccount.from_browser(WebAIProviderType.CHATGPT, browser="firefox", profile="default-release")

    async with AsyncChatGPTWebAIProvider(account) as provider:
        models = await provider.models.list()
        chat = await provider.chats.create("Quick start")
        operation = chat.responses.create("Hello!", model=models[0])

        async for event in operation.stream():
            if isinstance(event, OutputDelta):
                print(event.delta, end="", flush=True)


asyncio.run(main())
```

For blocking code, `ChatGPTWebAIProvider(account)` executes directly on the calling thread without spawning a background event loop.

### Rust (`webai-provider` + `webai-provider-browser-auth`)

```rust
use webaiprovider::{
    Account, AsyncChatGPTWebAIProvider, ChatGPTModels, ChatGPTWebAIProvider,
    ProviderType, StreamEventKind, ToolKind,
};
use webaiprovider_browser_auth::prelude::*;

// Optional: inspect detected profiles (`Account::list_profiles(Some("firefox"))`)
let _profiles = Account::list_profiles(None)?;

// Blocking (caller thread; None/None uses the OS default browser & profile):
let provider = ChatGPTWebAIProvider::from_browser(None, None)?;
// Or target a specific browser/profile:
// let provider = ChatGPTWebAIProvider::from_browser(Some("firefox"), Some("default-release"))?;
provider.open()?;
let reply = provider
    .chats()
    .send("Hello!")
    .model(ChatGPTModels::GPT_6_2_AUTO)
    .tool(ToolKind::WebSearch)
    .collect()?;
println!("{}", reply.text);
provider.close()?;

// Async (runtime-agnostic A2 reactor: works on tokio, smol, async-std, tauri, etc.):
let async_provider = AsyncChatGPTWebAIProvider::from_browser_async(None, None).await?;
async_provider.open().await?;
let mut stream = async_provider.chats().send("Hello!").stream();
while let Some(item) = stream.next().await {
    let ev = item?;
    if ev.kind == StreamEventKind::OutputDelta { print!("{}", ev.text); }
}
async_provider.close().await?;
```

### Node.js (`webai-provider` + `@webai-provider/browser-auth`)

```ts
import {
  Account,
  ChatGPTModels,
  ChatGPTWebAIProvider,
  StreamEventKind,
} from "webai-provider";

// Optional: inspect detected profiles (`await Account.listProfiles("firefox")`)
const _profiles = await Account.listProfiles();

// Uses the OS default browser & profile by default; pass `{ browser, profile }` to override:
await using provider = await ChatGPTWebAIProvider.fromBrowser();
// await using provider = await ChatGPTWebAIProvider.fromBrowser({
//   browser: "firefox",
//   profile: "default-release",
// });

for await (const ev of provider.chats.stream("Hello!", { model: ChatGPTModels.GPT_6_2_AUTO })) {
  if (ev.kind === StreamEventKind.OutputDelta) process.stdout.write(ev.text);
}
```

---

## Architecture

- **Shared C99 / C++20 Foundation (`libwebaiprovider`):**
  - Native non-blocking **A2 reactor** (`wp_reactor_*` over `libcurl` multi socket/timer callbacks), unified streaming engine (`wp_operation_*` with observer replay and `CURLPAUSE_RECV` backpressure), atomic C99 credential store (`wp_store_*` with `0o600` + `O_NOFOLLOW`), hierarchical `CancelToken`, `Account` + `CookiePolicy` + SHA-256 `session_fingerprint`, and origin-bound client lifecycle (`Created` → `Opening` → `Open` → `Closing` → `Closed`).
  - Native C++20 provider engines for **ChatGPT** (SSE + C++ Sentinel VM + PoW/FNV-1a/XOR), **Claude** (SSE + org discovery), **Gemini** (UTF-16 JSPB + anti-XSSI prefix), and **Grok** (NDJSON), sharing `BoundedCache` + `SingleFlight` model catalogs, `verify_account`, `chats` CRUD (`prepare`, `edit`, `retry`, `branch`, `move_to_project`, `download_resource`), attachments, full `projects` CRUD (`list_chats`, `options`, `memory_share`, `attachments`), Deep Research (`start`, `approve`, `poll`, `cancel`), and unified speech-to-text audio engines (`audio_open_stream`, `transcribe`, `transcribe_stream`, `inspect`, `limits`).
  - Standalone incremental `SseDecoder` and `JspbDecoder`, bounded `lz4_compress` / `lz4_decompress`, HTTP `parse_retry_after_ms`, Markdown/source/artifact/file extractors (`details.h`), origin-pinned HTTP & WebSocket transport (`wp_transport_*`, `wp_ws_*` with RFC 6455 raw fallback), `SentinelRuntime`, and pluggable `wp_allocator_t` / `wp_transport_vtable_t`.
- **Optional `browser-auth` Desktop Add-ons:**
  - Profile discovery (`list_profiles`), Chromium `Local State` & Firefox SQLite snapshot cookie extraction (`extract_cookies`, `extract_cookies_from_profile`), live loopback CDP cookie capture (`cdp_extract_cookies`), and automated interactive browser login (`login_interactive`) across C, Python, Rust, and Node.js.
- **Idiomatic Language SDKs (`C++20`, `Python`, `Rust`, `Node.js`):**
  - Thin, strictly typed `WebAIProvider` / `AsyncWebAIProvider` facades with concrete subclasses (`ChatGPTWebAIProvider`, `ClaudeWebAIProvider`, `GeminiWebAIProvider`, `GrokWebAIProvider`), hand-authored static model/effort catalogs (`ChatGPTModels`, `ClaudeModels`, `GeminiModels`, `GrokModels`, `Models`), unified `Audio` / `AsyncAudio`, and `EventBus` (`flowevent` in Python; zero-dependency `flowevent`-compatible `EventBus` in C++20, Rust, and Node.js). Async I/O runs directly on each host's non-blocking reactor (Python `asyncio`, Node.js `libuv`, Rust shared C reactor) with zero thread-per-request overhead.

See [Native Core Architecture][arch-docs] and [Events, Transport, and Errors][events-docs] for detailed internals.

---

## Security & Behavior

- Browser credentials are read strictly locally; no credentials or messages are sent to any third-party backend.
- Keep cookie files (`FileCredentialStore` writes `0o600` atomically) and tokens out of logs and source control.
- Downloaders and transports validate public destinations, pin resolved DNS addresses, and reject redirects (`3xx`).
- Neither `libwebaiprovider` nor `webai-provider` blindly retries `HTTP 429` (`RateLimited`) or `POST` mutations; check `message_submitted == false` / `RequestNotSentError` before retrying.

### Gemini Transport & Bot-Verification Note

- **Plain-language summary:** Google has tightened anti-bot checks on Gemini's newer web flow. Because WebAI Provider is designed to stay lightweight and never embeds a hidden browser or attempts to bypass anti-bot challenges, it intentionally keeps using the established direct Gemini web transport. In practice, temporary/fresh chats remain fast, while saved (persistent) chats, follow-up turns, retries, and Deep Research can respond more slowly than in a browser—and if Google rotates your session cookies, you may occasionally see an error (such as `code=1097`) that clears after refreshing cookies or signing in again.
- **Technical details:**
  - The engine keeps using the non-browser `StreamGenerate` / `batchexecute` protocol with `SNlM0e` / `f.sid` session tokens, hydrated `r_...` / `rc_...` continuation metadata (`get_chat_async()` and cold-cache fallback in `send_stream_async()`), `b[96] = 1` for new persistent/Deep Research turns, `MaZiqc` (`/notebooks/view`) for notebook chat listing, and WebChannel v8 S3 batching (`256 KiB` / `16`-frame cap) for audio transcription.
  - Newer browser-only attestation (`BotGuard`/`WAA`) is **intentionally not emulated or bypassed**, and headless browser bridging is not bundled, keeping memory/CPU overhead minimal and avoiding brittle browser automation.
  - Streaming HTTP transfers use low-speed stall detection (`CURLOPT_LOW_SPEED_LIMIT=1` + `CURLOPT_LOW_SPEED_TIME`) with extended caps (`max(base_timeout * 3, 180s)` and `120s` Deep Research tool timeout) to accommodate slower persistent Gemini responses without premature 60s aborts.

---

## Development & Verification

```bash
# Run all language suites (C/C++, Python, Rust, Node.js)
./run_tests.sh

# Individual suites, ASan, or live provider API matrix
./tests/run_tests_c.sh
python bindings/python/tests/run_tests.py
./bindings/rust/tests/run_tests_rust.sh
./bindings/nodejs/tests/run_tests_node.sh
./run_live_tests.sh

# Lint, formatting, C99 benchmarks & packaging checks
ruff check . && ruff format --check .
./build/release/wp_benchmarks --quick
python -m build --sdist --wheel && twine check dist/*
```

For the offline pure-C99 performance & invariant suite, see [benchmarks/README.md][benchmarks-guide].

---

## Dependencies & Licensing

- **Native Core (`libwebaiprovider`):** C99/C++20, `libcurl` (or `curl-impersonate`), OpenSSL/BoringSSL, `liblz4`, `yyjson` *(no SQLite dependency)*.
- **Desktop `browser-auth` Add-ons (`webaiprovider_browser_auth`):** `sqlite3` — used **solely** by the optional desktop add-on to read local Chromium/Firefox browser cookie databases *(omitted when `WP_BUILD_ADDONS=OFF`)*.
- **Python (`webai-provider`):** `webaiprovider._core` C extension (`libwebaiprovider`), [flowevent][flowevent-repo] *(optional `webai-provider[browser-auth]` extra for local cookie/CDP/interactive browser login)*.

Licensed under **GPL-3.0-only**. See [LICENSE][license] and [COPYRIGHT][copyright].

[ci-shield]: https://img.shields.io/github/actions/workflow/status/TahsinCr/webai-provider/ci.yml?branch=main&event=push&label=CI&style=for-the-badge&logo=github&logoColor=white
[native-shield]: https://img.shields.io/badge/Native-C99%20%2F%20C%2B%2B20-00599C?style=for-the-badge&logo=c&logoColor=white
[rust-shield]: https://img.shields.io/badge/Rust-2021-CE422B?style=for-the-badge&logo=rust&logoColor=white
[python-shield]: https://img.shields.io/badge/Python-3.10%2B-3776AB?style=for-the-badge&logo=python&logoColor=white
[node-shield]: https://img.shields.io/badge/Node.js-18%2B-339933?style=for-the-badge&logo=nodedotjs&logoColor=white
[cargo-shield]: https://img.shields.io/crates/v/webai-provider?label=Cargo&style=for-the-badge&logo=rust&logoColor=white&color=CE422B
[pypi-shield]: https://img.shields.io/pypi/v/webai-provider?label=PyPI&style=for-the-badge&logo=pypi&logoColor=white&color=3776AB
[npm-shield]: https://img.shields.io/npm/v/webai-provider?label=npm&style=for-the-badge&logo=npm&logoColor=white&color=CB3837
[ts-shield]: https://img.shields.io/badge/Types-TypeScript-3178C6?style=for-the-badge&logo=typescript&logoColor=white
[license-shield]: https://img.shields.io/badge/License-GPL--3.0--only-007EC6?style=for-the-badge
[sponsor-shield]: https://img.shields.io/badge/Sponsor-EA4AAA?style=for-the-badge&logo=githubsponsors&logoColor=white

[ci-url]: https://github.com/TahsinCr/webai-provider/actions/workflows/ci.yml
[rust-url]: https://www.rust-lang.org/
[python-url]: https://www.python.org/downloads/
[node-url]: https://nodejs.org/
[cargo-url]: https://crates.io/crates/webai-provider
[cargo-auth-url]: https://crates.io/crates/webai-provider-browser-auth
[pypi-url]: https://pypi.org/project/webai-provider/
[pypi-auth-url]: https://pypi.org/project/webaiprovider-browser-auth/
[npm-url]: https://www.npmjs.com/package/webai-provider
[npm-auth-url]: https://www.npmjs.com/package/@webai-provider/browser-auth
[sponsor-url]: https://github.com/sponsors/TahsinCr

[readme-tr]: README-TR.md
[readme-ru]: README-RU.md
[packages]: #packages--sdks
[install]: #install--build
[quick-start]: #quick-start
[architecture]: #architecture
[security]: #security--behavior
[development]: #development--verification
[dependencies]: #dependencies--licensing
[docs]: docs/en/README.md
[docs-tr]: docs/tr/README.md
[arch-docs]: docs/en/native-core.md
[events-docs]: docs/en/events-transport-and-errors.md
[tools-docs]: docs/en/tools-and-deep-research.md
[audio-docs]: docs/en/audio-and-transcription.md
[benchmarks-guide]: benchmarks/README.md
[repository]: https://github.com/TahsinCr/webai-provider
[changelog]: CHANGELOG.md
[releases]: https://github.com/TahsinCr/webai-provider/releases/latest
[license]: LICENSE
[copyright]: COPYRIGHT
[flowevent-repo]: https://github.com/TahsinCr/python-flowevent
