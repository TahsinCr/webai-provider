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

> **Scope note:** WebAI Provider is an independent client library for web AI chat sessions. Available models, features, and usage limits depend on your web AI subscription and account tier. Provider websites and private web protocols can change without notice. This project is not affiliated with OpenAI, Anthropic, Google, or xAI.

[Packages & SDKs][packages] · [Install & Build][install] · [Quick Start][quick-start] · [Architecture][architecture] · [Security][security] · [Development][development] · [Dependencies][dependencies]

---

## Packages & SDKs

All four language targets share the same `libwebaiprovider` C99 ABI and C++20 core. Desktop **browser-auth** add-ons are packaged separately so mobile and server builds (`WP_BUILD_ADDONS=OFF`) have zero SQLite or browser dependencies.

| Language | Core Package | Desktop `browser-auth` Add-on | Runtime / Standard |
| --- | --- | --- | --- |
| **C / C++20** | `libwebaiprovider` *(CMake static/shared)* | `libwebaiprovider_browser_auth` | C99 ABI / C++20 |
| **Python** | [`webai-provider`][pypi-url] *(PyPI)* | [`webaiprovider-browser-auth`][pypi-auth-url] *(PyPI)* | Python 3.10+ (sync & `asyncio`) |
| **Rust** | [`webaiprovider`][cargo-url] *(crates.io)* | [`webaiprovider-browser-auth`][cargo-auth-url] | Rust 2021 (sync & runtime-agnostic async) |
| **Node.js** | [`webaiprovider`][npm-url] *(npm)* | [`@webaiprovider/browser-auth`][npm-auth-url] | Node.js 18+ (N-API v8 + TypeScript) |

> **[English documentation][docs]** · **[Türkçe belgeler][docs-tr]** — installation guides, streaming, models, projects, [tools & deep research][tools-docs], [audio & speech-to-text][audio-docs], and the full multi-language API reference in **C → Python → Rust → Node.js** order.

---

## Install & Build

### 1. C / C++20 (CMake)

```bash
cmake --preset release
cmake --build --preset release

# Exclude desktop addons & SQLite for Android/iOS or server builds:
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
cargo add webaiprovider
# Optional desktop browser cookie & CDP extraction crate:
cargo add webaiprovider-browser-auth
```

### 4. Node.js

Ships with prebuilt N-API binaries for `linux-x64`, `linux-arm64`, `darwin-arm64`, `darwin-x64`, and `win32-x64` (with automatic CMake source fallback):

```bash
npm install webaiprovider
# Optional desktop browser cookie & CDP extraction add-on:
npm install @webaiprovider/browser-auth
```

---

## Quick Start

### C (`C99 ABI`)

```c
#include <stdio.h>
#include "webaiprovider/webaiprovider.h"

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

    wp_kv_t cookies[] = {{WP_STR_LIT("__Secure-next-auth.session-token"), WP_STR_LIT("<token>")}};
    wp_account_options_t acc_opts;
    wp_account_options_init(&acc_opts);
    acc_opts.provider = WP_PROVIDER_CHATGPT;
    acc_opts.cookies = (wp_kv_list_t){cookies, 1};

    wp_account_t *acc = NULL;
    wp_account_create(rt, &acc_opts, &acc, &err);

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
    account = WebAIAccount.from_browser(WebAIProviderType.CHATGPT, browser="firefox")

    async with AsyncChatGPTWebAIProvider(account) as provider:
        models = await provider.models.list()
        chat = await provider.chats.create("Quick start")
        operation = chat.responses.create("Hello!", model=models[0])

        async for event in operation.stream():
            if isinstance(event, OutputDelta):
                print(event.delta, end="", flush=True)


asyncio.run(main())
```

For blocking code, `ChatGPTWebAIProvider(account)` executes directly on the calling thread without spawning a background event loop. When disk cookie decryption is blocked (such as Windows `v20` App-Bound Encryption), use `WebAIAccount.from_login(provider)` or CDP extraction via `browser-auth`.

### Rust (`webaiprovider`)

```rust
use webaiprovider::{
    AsyncClient, ChatSendBuilder, Client, ProviderType, StreamEventKind, ToolKind,
};

// Blocking (zero dependencies, caller thread):
let client = Client::from_cookies(
    ProviderType::ChatGPT,
    [("__Secure-next-auth.session-token", "<token>")],
)?;
client.open()?;
let reply = client
    .chats()
    .send("Hello!")
    .tool(ToolKind::WebSearch)
    .collect()?;
println!("{}", reply.text);
client.close()?;

// Async (runtime-agnostic: works identically on tokio, smol, async-std, tauri, etc.):
let async_client = AsyncClient::from_cookies(
    ProviderType::ChatGPT,
    [("__Secure-next-auth.session-token", "<token>")],
)?;
async_client.open().await?;
let mut stream = async_client.chats().send("Hello!").stream();
while let Some(item) = stream.next().await {
    let ev = item?;
    if ev.kind == StreamEventKind::OutputDelta { print!("{}", ev.text); }
}
async_client.close().await?;
```

### Node.js (`webaiprovider`)

```ts
import { ProviderType, StreamEventKind, WebAIProvider } from "webaiprovider";

await using provider = await WebAIProvider.open(ProviderType.ChatGPT, {
  "__Secure-next-auth.session-token": "<token>",
});

for await (const ev of provider.chats.stream("Hello!")) {
  if (ev.kind === StreamEventKind.OutputDelta) process.stdout.write(ev.text);
}
```

---

## Architecture

- **Shared C99 / C++20 Foundation (`libwebaiprovider`):**
  - Native `Runtime` (`CURLSH*` shared connection/DNS/cookie pool), hierarchical `CancelToken` (`curl_multi_wakeup()` instant abort), `Account` + `CookiePolicy` + SHA-256 `session_fingerprint`, and origin-bound `Client` lifecycle (`Created` → `Opening` → `Open` → `Closing` → `Closed`).
  - Native C++20 provider engines for **ChatGPT** (SSE + C++ Sentinel VM + PoW/FNV-1a/XOR), **Claude** (SSE + org discovery), **Gemini** (UTF-16 JSPB + anti-XSSI prefix), and **Grok** (NDJSON), sharing `BoundedCache` + `SingleFlight` model catalogs, `verify_account`, `chats` CRUD (`prepare`, `edit`, `retry`, `branch`, `move_to_project`, `download_resource`), attachments, full `projects` CRUD (`list_chats`, `options`, `attachments`), Deep Research (`start`, `approve`, `poll`, `cancel`), and unified speech-to-text audio engines (`audio.open_stream`, `transcribe`, `transcribe_stream`, `limits`).
  - Standalone incremental `SseDecoder` and `JspbDecoder`, bounded `lz4_compress` / `lz4_decompress`, HTTP `parse_retry_after_ms`, origin-pinned HTTP & WebSocket transport (`wp_transport_*`, `wp_ws_*` with RFC 6455 raw fallback), `SentinelRuntime`, and pluggable `wp_allocator_t` / `wp_transport_vtable_t`.
- **Optional `browser-auth` Desktop Add-ons:**
  - Profile discovery (`list_profiles`), Chromium `Local State` & Firefox SQLite snapshot cookie extraction (`extract_cookies`, `extract_cookies_from_profile`), live loopback CDP cookie capture (`cdp_extract_cookies`), and automated interactive browser login (`login_interactive`) across C, Python, Rust, and Node.js.
- **Idiomatic Language SDKs (`Python`, `Rust`, `Node.js`):**
  - Thin, zero-duplication language facades over `libwebaiprovider` achieving full capability parity across **C/C++20**, **Python** (sync & `asyncio` OOP API + `flowevent` `EventBus`), **Rust** (`Client` / runtime-agnostic `AsyncClient` + `AudioStream` + fluent builders), and **Node.js** (`WebAIProvider` with `EventEmitter`, `AbortSignal`, `Symbol.asyncDispose`, `AudioStream`, and full TypeScript definitions).

See [Native Core Architecture][arch-docs] and [Events, Transport, and Errors][events-docs] for detailed internals.

---

## Security & Behavior

- Browser credentials are read strictly locally; no credentials or messages are sent to any third-party backend.
- Keep cookie files (`FileCredentialStore` writes `0o600` atomically) and tokens out of logs and source control.
- Downloaders and transports validate public destinations, pin resolved DNS addresses, and reject redirects (`3xx`).
- Neither `libwebaiprovider` nor `webai-provider` blindly retries `HTTP 429` (`RateLimited`) or `POST` mutations; check `message_submitted == false` / `RequestNotSentError` before retrying.

---

## Development & Verification

```bash
# Run all language suites (C/C++, Python, Rust, Node.js)
./run_tests.sh

# Individual suites, ASan, or live provider API matrix
./scripts/run_tests_c.sh
python scripts/run_tests.py
./scripts/run_tests_rust.sh
./scripts/run_tests_node.sh
./run_live_tests.sh

# Lint, formatting, C99 benchmarks & packaging checks
ruff check . && ruff format --check .
./build/release/wp_benchmarks --quick
python -m build --sdist --wheel && twine check dist/*
```

For the offline pure-C99 performance & invariant suite, see [benchmarks/README.md][benchmarks-guide].

---

## Dependencies & Licensing

- **Native Core (`libwebaiprovider`):** C99/C++20, `libcurl` (or `curl-impersonate`), OpenSSL/BoringSSL, `liblz4`, `yyjson`, `sqlite3` *(optional desktop `browser_auth` only)*.
- **Python (`webai-provider`):** `webaiprovider._core` C extension (`libwebaiprovider`), `orjson`, [flowevent][flowevent-repo], [flowpipeline][flowpipeline-repo], [flowcoord][flowcoord-repo] *(optional `webaiprovider-browser-auth` extra for local cookie/CDP/interactive browser login)*.

Licensed under **GPL-3.0-only**. See [LICENSE][license] and [COPYRIGHT][copyright].

[ci-shield]: https://img.shields.io/github/actions/workflow/status/TahsinCr/webai-provider/ci.yml?branch=main&event=push&label=CI&style=for-the-badge&logo=github&logoColor=white
[native-shield]: https://img.shields.io/badge/Native-C99%20%2F%20C%2B%2B20-00599C?style=for-the-badge&logo=c&logoColor=white
[rust-shield]: https://img.shields.io/badge/Rust-2021-CE422B?style=for-the-badge&logo=rust&logoColor=white
[python-shield]: https://img.shields.io/badge/Python-3.10%2B-3776AB?style=for-the-badge&logo=python&logoColor=white
[node-shield]: https://img.shields.io/badge/Node.js-18%2B-339933?style=for-the-badge&logo=nodedotjs&logoColor=white
[cargo-shield]: https://img.shields.io/crates/v/webaiprovider?label=Cargo&style=for-the-badge&logo=rust&logoColor=white&color=CE422B
[pypi-shield]: https://img.shields.io/pypi/v/webai-provider?label=PyPI&style=for-the-badge&logo=pypi&logoColor=white&color=3776AB
[npm-shield]: https://img.shields.io/npm/v/webaiprovider?label=npm&style=for-the-badge&logo=npm&logoColor=white&color=CB3837
[ts-shield]: https://img.shields.io/badge/Types-TypeScript-3178C6?style=for-the-badge&logo=typescript&logoColor=white
[license-shield]: https://img.shields.io/badge/License-GPL--3.0--only-007EC6?style=for-the-badge
[sponsor-shield]: https://img.shields.io/badge/Sponsor-EA4AAA?style=for-the-badge&logo=githubsponsors&logoColor=white

[ci-url]: https://github.com/TahsinCr/webai-provider/actions/workflows/ci.yml
[rust-url]: https://www.rust-lang.org/
[python-url]: https://www.python.org/downloads/
[node-url]: https://nodejs.org/
[cargo-url]: https://crates.io/crates/webaiprovider
[cargo-auth-url]: https://crates.io/crates/webaiprovider-browser-auth
[pypi-url]: https://pypi.org/project/webai-provider/
[pypi-auth-url]: https://pypi.org/project/webaiprovider-browser-auth/
[npm-url]: https://www.npmjs.com/package/webaiprovider
[npm-auth-url]: https://www.npmjs.com/package/@webaiprovider/browser-auth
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
[flowpipeline-repo]: https://github.com/TahsinCr/python-flowpipeline
[flowcoord-repo]: https://github.com/TahsinCr/python-flowcoord
