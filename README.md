[![CI][ci-shield]][ci-url]
[![PyPI][pypi-shield]][pypi-url]
[![C99 ABI / C++20][native-shield]][arch-docs]
[![Python 3.10+][python-shield]][python-url]
[![GPL-3.0-only][license-shield]][license]
[![Sponsor][sponsor-shield]][sponsor-url]

**English** | [Türkçe][readme-tr] | [Русский][readme-ru]

# WebAI Provider (`v3.0.0`)

[Repository][repository] · [Changelog][changelog] · [Latest release][releases] · [Native Core Architecture][arch-docs] · [GPL-3.0 License][license]

Multi-language clients for **ChatGPT**, **Claude**, **Gemini**, and **Grok** web sessions powered by a shared **C++20 / C99 ABI native core (`libwebaiprovider`)**, with official SDKs in **C/C++20**, **Python** (`webai-provider`, async & blocking), **Rust** (`webaiprovider`), and **Node.js** (`webaiprovider`, N-API v8 + TypeScript), plus optional desktop **`browser-auth`** add-ons for local browser cookie and CDP extraction.

> **[English documentation][docs]** · **[Türkçe belgeler][docs-tr]** — installation & build guides, live chat streaming, model/project management, [tools & deep research][tools-docs], [audio & speech-to-text][audio-docs], and the multi-language API reference, presented side-by-side in order **C → Python → Rust → Node.js**.

> **Note:** Available models, features, and usage limits depend on your web AI subscription and account tier. Provider websites and private web protocols can change without notice. This project is independent and is not affiliated with OpenAI, Anthropic, Google, or xAI.

---

## Install & Build

All four language targets share `libwebaiprovider` (`v3.0.0`). Optional desktop **browser-auth** libraries live separately so mobile/server targets (`WP_BUILD_ADDONS=OFF`) have zero SQLite or browser dependencies.

### 1. C (`C99 ABI` / `C++20` via CMake)

```bash
cmake --preset release
cmake --build --preset release
# Exclude desktop addons & SQLite for Android/iOS or server builds:
cmake -B build/mobile -DWP_BUILD_ADDONS=OFF -DWP_BUILD_BENCHMARKS=OFF -DWP_BUILD_TESTS=OFF
```

### 2. Python (`webai-provider` — Python 3.10+)

```bash
pip install webai-provider
# Optional native desktop browser profile & cookie extraction add-on:
pip install -e ./bindings/python/browser-auth
```

### 3. Rust (`webaiprovider`)

Single flattened crate bundling safe ergonomic views and raw `webaiprovider::sys` FFI (`Cargo.toml` workspace member), plus optional `webaiprovider-browser-auth`:

```toml
[dependencies]
webaiprovider = { path = "bindings/rust/webaiprovider" }
webaiprovider-browser-auth = { path = "bindings/rust/browser-auth" }
```

### 4. Node.js (`webaiprovider` — Node 18+)

Pure-C99 Node-API (`napi_async_work` + `napi_threadsafe_function`) with TypeScript definitions and optional `@webaiprovider/browser-auth`:

```bash
npm run build
npm --prefix bindings/nodejs/browser-auth run build
```

---

## Quick Start (`C` → `Python` → `Rust` → `Node.js`)

### 1. C (`C99 ABI`)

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

### 2. Python (`AsyncWebAIProvider` & `WebAIProvider`)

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

For blocking code, `ChatGPTWebAIProvider(account)` executes directly on the calling thread without spawning a background event loop. When disk cookie decryption is blocked (such as Windows v20 App-Bound Encryption), use `WebAIAccount.from_login(provider)` or CDP extraction via `browser-auth`.

### 3. Rust (`webaiprovider`)

```rust
use webaiprovider::{
    Account, AsyncChatSendOptions, AsyncClient, ChatSendOptions, Client, ProviderType, Runtime,
    StreamEventKind,
};

// Blocking (zero dependencies, caller thread):
let rt = Runtime::new()?;
let account = Account::from_cookies(&rt, ProviderType::ChatGPT, &[("__Secure-next-auth.session-token", "<token>")])?;
let mut client = Client::create(&rt, &account)?;
client.open()?;

client.chats().send_stream("Hello!", &ChatSendOptions::default(), |ev| {
    if ev.kind == StreamEventKind::OutputDelta { print!("{}", ev.text); }
    true
})?;
client.close()?;

// Async (runtime-agnostic: works identically on tokio, smol, async-std, tauri, etc.):
let async_client = AsyncClient::create(&rt, &account)?;
async_client.open().await?;
let mut stream = async_client.chats().stream("Hello!", &AsyncChatSendOptions::default());
while let Some(item) = stream.next().await {
    let ev = item?;
    if ev.kind == StreamEventKind::OutputDelta { print!("{}", ev.text); }
}
async_client.close().await?;
```

### 4. Node.js (`webaiprovider`)

```js
import { Account, Client, ProviderType, Runtime, StreamEventKind } from "webaiprovider";

const runtime = new Runtime(0);
const account = new Account(runtime, ProviderType.ChatGPT, { "__Secure-next-auth.session-token": "<token>" });
const client = new Client(runtime, account);

await client.open();
for await (const ev of client.chats.stream("Hello!")) {
  if (ev.kind === StreamEventKind.OutputDelta) process.stdout.write(ev.text);
}
await client.close();
```

---

## Core Architecture & Features

- **Shared C99 / C++20 Foundation (`libwebaiprovider`):**
  - Native `Runtime` (`CURLSH*` shared connection/DNS/cookie pool), hierarchical `CancelToken` (`curl_multi_wakeup()` instant abort), `Account` + `CookiePolicy` + SHA-256 `session_fingerprint`, and origin-bound `Client` lifecycle (`Created` → `Opening` → `Open` → `Closing` → `Closed`).
  - Native C++20 engines for **ChatGPT** (SSE + compiled C99 Sentinel PoW/FNV-1a/XOR), **Claude** (SSE + org discovery), **Gemini** (UTF-16 JSPB + anti-XSSI prefix), and **Grok** (NDJSON), sharing `BoundedCache` (`300 s` TTL) + `SingleFlight` model catalogs, paginated `chats` CRUD & branching, `projects.list_page`, `audio.limits`, and `research.cancel`.
  - Decoupled incremental `SseDecoder`, `JspbDecoder`, bounded `lz4_compress` / `lz4_decompress`, HTTP `parse_retry_after_ms`, origin-pinned HTTP & WebSocket engines (`wp_transport_*`, `wp_ws_*`), and pluggable `wp_allocator_t` / `wp_transport_vtable_t`.
- **Optional `browser-auth` Desktop Add-ons:**
  - Profiles discovery (`list_profiles`), Chromium `Local State` & Firefox SQLite snapshot cookie extraction (`extract_cookies`, `extract_cookies_from_profile`), and live loopback CDP cookie capture (`cdp_extract_cookies`) available cleanly in C, Python, Rust, and Node.js.
- **High-Level Python SDK (`webai-provider`):**
  - Dual sync (`WebAIProvider`) and async (`AsyncWebAIProvider`) OOP API backed transparently by `webaiprovider._core` when compiled, adding `Chat` / `Message` / `Response` / `ResponseParts` (`ThinkingPart`, `ToolPart`, `TextPart`), `MessageOperation` (`wait_for()`, `OperationHooks`), `chat.move_to()`, `get_with_responses()`, full `Project` & `project.attachments` CRUD, `flowevent`-backed `EventBus` / `AsyncEventBus`, `WebSearchTool` / `ImageGenerationTool` / `DeepResearchTool` (`start_research()`, `wait_research()`, `Artifact`), and zero-dependency `provider.audio` speech-to-text across all 4 providers ([Audio docs][audio-docs]).

---

## Low-Level Transport & Frame Decoders

All bindings expose origin-scoped configuration (`verify_tls`, `allow_private_ips`, timeouts, proxy) and standalone incremental frame decoders (`SseDecoder` / `SSEFrameDecoder`, `JspbDecoder` / `JSPBFrameDecoder`). In Python, `provider.transport` (`HTTPTransport`, `HttpSession`, `AsyncHTTPTransport`, `AsyncHttpSession`, `TransportConfig`) enforces strict path validation, DNS pinning, no redirects, and per-account rate-limit isolation; in C, `include/webaiprovider/transport.h` adds direct `wp_transport_*`, `wp_ws_*` WebSockets, and `wp_transport_vtable_t`.

See [05 · Events, Transport, and Errors][events-docs] for details across C, Python, Rust, and Node.js.

---

## Security & Behavior

- Browser credentials are read strictly locally; no credentials or messages are sent to any third-party SiopeChat backend.
- Keep cookie files (`FileCredentialStore` writes `0o600` atomically) and tokens out of logs and source control.
- Downloaders validate public destinations, pin resolved DNS addresses, and reject redirects (`3xx`).
- Neither `libwebaiprovider` nor `webai-provider` blindly retries `HTTP 429` (`RateLimited`) or `POST` mutations; check `message_submitted == false` / `RequestNotSentError` before retrying.

---

## Development & Verification

```bash
# Native C99 / C++20 build, sanitizer checks, tests & offline C99 benchmarks
cmake --preset release && cmake --build --preset release
ctest --preset release --output-on-failure
./build/release/wp_benchmarks --quick

# Python lint, formatting, unit tests & packaging checks
ruff check .
ruff format --check .
python run_tests.py
python -m build --sdist --wheel && twine check dist/*

# Rust & Node.js test suites
cargo test
npm test && npm --prefix bindings/nodejs/browser-auth test
```

For the offline pure-C99 performance & invariant suite, see [benchmarks/README.md][benchmarks-guide].

---

## Dependencies & Licensing

- **Native Core (`libwebaiprovider`):** C99/C++20, `libcurl` (curl-impersonate), OpenSSL/BoringSSL, `liblz4`, `yyjson`, `sqlite3` *(optional desktop `browser_auth` only)*.
- **Python (`webai-provider`):** `curl-cffi`, `orjson`, `lz4`, `browser-cookie3`, [flowevent][flowevent-repo], [flowpipeline][flowpipeline-repo], [flowcoord][flowcoord-repo].

Licensed under **GPL-3.0-only**. See [LICENSE][license] and [COPYRIGHT][copyright].

[ci-shield]: https://img.shields.io/github/actions/workflow/status/TahsinCr/webai-provider/ci.yml?branch=main&event=push&label=CI&style=for-the-badge&logo=github&logoColor=white
[pypi-shield]: https://img.shields.io/pypi/v/webai-provider?label=PyPI&style=for-the-badge&logo=pypi&logoColor=white
[native-shield]: https://img.shields.io/badge/Core-C99%20%2F%20C%2B%2B20-00599C.svg?style=for-the-badge&logo=c&logoColor=white
[python-shield]: https://img.shields.io/badge/Python-3.10%2B-3776AB.svg?style=for-the-badge&logo=python&logoColor=white
[license-shield]: https://img.shields.io/badge/license-GPL--3.0--only-blue.svg?style=for-the-badge
[sponsor-shield]: https://img.shields.io/badge/Sponsor-EA4AAA?style=for-the-badge&logo=githubsponsors&logoColor=white
[sponsor-url]: https://github.com/sponsors/TahsinCr
[ci-url]: https://github.com/TahsinCr/webai-provider/actions/workflows/ci.yml
[pypi-url]: https://pypi.org/project/webai-provider/
[python-url]: https://www.python.org/downloads/
[readme-tr]: README-TR.md
[readme-ru]: README-RU.md
[docs]: docs/en/README.md
[docs-tr]: docs/tr/README.md
[arch-docs]: docs/architecture/native-core.md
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
