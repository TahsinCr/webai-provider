[← Documentation Map](README.md) · [Next: 02 · Chats, Responses, and Streaming →](chats-and-streaming.md)

# 01 · Getting Started, Installation, and Accounts

This guide shows you how to build and install **WebAI Provider (`v3.2.0`)** in **C**, **Python**, **Rust**, and **Node.js**, read cookies from local desktop browsers via the optional `browser-auth` add-ons (or load your own credentials), manage account lifecycle, and send your first prompt.

---

## Contents

- [Build & Installation](#build--installation)
  - [C (`C99 ABI` / `C++20` via CMake)](#c-c99-abi--c20-via-cmake)
  - [Python (`webai-provider` & `webaiprovider-browser-auth`)](#python-webai-provider--webaiprovider-browser-auth)
  - [Rust (`webai-provider` & `webai-provider-browser-auth`)](#rust-webai-provider--webai-provider-browser-auth)
  - [Node.js (`webai-provider` & `@webai-provider/browser-auth`)](#nodejs-webai-provider--webai-providerbrowser-auth)
- [Quick Start: First Prompt Across All 4 Languages](#quick-start-first-prompt-across-all-4-languages)
- [Core Lifecycle Concepts (`Runtime`, `Account`, `Client`)](#core-lifecycle-concepts-runtime-account-client)
- [Browser Cookie Extraction (`browser-auth` Add-ons)](#browser-cookie-extraction-browser-auth-add-ons)
  - [Supported Browsers & OS Notes](#supported-browsers--os-notes)
  - [Profiles & Offline Cookie Extraction](#profiles--offline-cookie-extraction)
  - [Live CDP Extraction & Interactive Login](#live-cdp-extraction--interactive-login)
- [Direct Cookies, Policies, and Credential Stores](#direct-cookies-policies-and-credential-stores)
  - [Cookie Validation & Required Keys](#cookie-validation--required-keys)
  - [Python `CredentialStore` (`FileCredentialStore` / `MemoryCredentialStore`)](#python-credentialstore-filecredentialstore--memorycredentialstore)
- [Session Inspection & Verification (`session_status`, `authenticate`, `forget_session`)](#session-inspection--verification-session_status-authenticate-forget_session)

---

## Build & Installation

### C (`C99 ABI` / `C++20` via CMake)

Building `libwebaiprovider` (shared and static) requires a **C99 + C++20 compiler**, **CMake ≥ 3.22**, **Ninja**, **libcurl**, **OpenSSL** (or BoringSSL via `-DWP_TLS_BACKEND=boringssl`), **liblz4**, and **yyjson** (plus **sqlite3** when `WP_BUILD_ADDONS=ON`).

```bash
# Configure and build release shared/static libraries, addons, and CTest suite
cmake --preset release
cmake --build --preset release

# Verify native test suite (plus ASan+UBSan debug preset if desired)
ctest --preset release --output-on-failure

# For mobile / embedded targets without desktop SQLite or browser-auth:
cmake -B build/mobile -DWP_BUILD_ADDONS=OFF -DWP_BUILD_BENCHMARKS=OFF -DWP_BUILD_TESTS=OFF
```

Link against `libwebaiprovider` (`include/webaiprovider/webaiprovider.h` or header-only C++20 `webaiprovider.hpp`), and optionally `libwebaiprovider_browser_auth` (`include/webaiprovider/browser_auth.h`). See `cmake/toolchains/android-ndk.cmake` and `cmake/toolchains/ios.cmake` for cross-compilation toolchains.

### Python (`webai-provider` & `webaiprovider-browser-auth`)

Requires **Python 3.10+**. Installing from PyPI or source compiles the optional `webaiprovider._core` C99 accelerator and Sentinel extension automatically when a C compiler and CMake/headers are available, falling back cleanly to pure Python where appropriate:

```bash
# Core Python package (async + sync high-level SDK)
python -m pip install webai-provider

# Optional native desktop browser profile & SQLite/CDP cookie extraction add-on
python -m pip install "webai-provider[browser-auth]"

# Development installation from repository root
python -m pip install -e '.[dev]'
```

To build the optional desktop add-on, first build the CMake release preset with `WP_BUILD_ADDONS=ON`. Outside the repository, set `WP_CORE_LIB_DIR` to the directory containing both static libraries.

Check your installed version anytime via `python -m pip show webai-provider`.

### Rust (`webai-provider` & `webai-provider-browser-auth`)

In your workspace or crate (`bindings/rust/`), depend on the single flattened `webai-provider` crate (which exports `use webaiprovider::*` and bundles `webaiprovider::sys` C99 FFI) and optionally `webai-provider-browser-auth`:

```toml
[dependencies]
webaiprovider = { package = "webai-provider", path = "bindings/rust/webaiprovider" }
# Optional desktop browser cookie extraction add-on:
webaiprovider_browser_auth = { package = "webai-provider-browser-auth", path = "bindings/rust/browser-auth" }
```

```bash
# Build and run Rust integration tests across the workspace
cargo test
```

### Node.js (`webai-provider` & `@webai-provider/browser-auth`)

In 3.2.0, `cmake --install build/release --prefix "$PWD/target/local"` installs core headers and libraries locally. Point `WP_CORE_LIB_DIR` at the installed static library directory. The Node addon requires Node and libuv headers. After building, use `npm run test:offline` to verify SDK contracts without an account.

For an offline installation with npm 12, run `npm run pack:local` from the checkout after building. Install the resulting host-specific tarball from `target/npm-local/` in your consuming project with `npm install --offline /absolute/path/to/webai-provider-3.2.0-linux-x64.tgz` on Linux x64. This private package includes the local addon, needs the same system libraries and runs no install scripts. Ordinary source packages and CI prebuilds retain their existing behavior.

Requires **Node.js 18+** and `node-gyp`. Native addons compile pure C99 Node-API (`wp_napi.c`) bindings against `libwebaiprovider` (and `libwebaiprovider_browser_auth` for the add-on):

Build the native libraries first. In a checkout, `npm install` reuses the CMake release build. When installing from npm, set `WP_CORE_LIB_DIR` to the absolute path of the matching static libraries before installing. To recompile the bindings, use `npm run build`. Running `node-gyp rebuild` directly deletes the entire `build/` directory, including the CMake output.

If npm blocks dependency install scripts, review the affected packages with `npm install-scripts ls`. Approve only the packages you trust in the consuming project, then rerun the installation with `npm ci`.

```bash
# Build core Node.js addon and run tests
npm run build
npm test

# Optional @webai-provider/browser-auth add-on
npm --prefix bindings/nodejs/browser-auth run build
npm --prefix bindings/nodejs/browser-auth test
```

[Back to top](#contents)

---

## Quick Start: First Prompt Across All 4 Languages

The examples below establish a session and stream a response using cookies you already hold (browser extraction is shown in the next section).

### 1. C (`C99 ABI`)

```c
#include <stdio.h>
#include "webaiprovider/webaiprovider.h"

static int on_stream_event(const wp_stream_event_t *ev, void *userdata) {
    (void)userdata;
    if (ev->kind == WP_EVENT_OUTPUT_DELTA && ev->text.data != NULL) {
        fwrite(ev->text.data, 1, ev->text.len, stdout);
        fflush(stdout);
    }
    return 0; /* 0 = continue streaming; non-zero = abort (WP_ERR_CANCELLED) */
}

int main(void) {
    wp_error_t err;
    wp_error_init(&err);

    wp_runtime_options_t rt_opts;
    wp_runtime_options_init(&rt_opts);
    wp_runtime_t *rt = NULL;
    if (wp_runtime_create(&rt_opts, &rt, &err) != WP_OK) goto fail;

    wp_kv_t cookies[] = {
        {WP_STR_LIT("__Secure-next-auth.session-token"), WP_STR_LIT("<your-token>")},
    };
    wp_account_options_t acc_opts;
    wp_account_options_init(&acc_opts);
    acc_opts.provider = WP_PROVIDER_CHATGPT;
    acc_opts.id = WP_STR_LIT("personal");
    acc_opts.cookies = (wp_kv_list_t){cookies, 1};

    wp_account_t *account = NULL;
    if (wp_account_create(rt, &acc_opts, &account, &err) != WP_OK) goto fail;

    wp_client_options_t cli_opts;
    wp_client_options_init(&cli_opts);
    wp_client_t *client = NULL;
    if (wp_client_create(rt, account, &cli_opts, &client, &err) != WP_OK) goto fail;
    if (wp_client_open(client, &err) != WP_OK) goto fail;

    wp_chat_send_options_t send_opts;
    wp_chat_send_options_init(&send_opts);
    send_opts.prompt = WP_STR_LIT("Hello! Summarize who you are in two sentences.");

    wp_timing_snapshot_t timing = {.struct_size = sizeof(timing)};
    if (wp_chats_send_stream(client, &send_opts, on_stream_event, NULL, &timing, &err) != WP_OK) {
        goto fail;
    }

    printf("\nCompleted in %.1f ms\n", timing.total_ms);
    wp_client_close(client, &err);
    wp_client_destroy(client);
    wp_account_destroy(account);
    wp_runtime_destroy(rt);
    wp_error_reset(&err);
    return 0;

fail:
    fprintf(stderr, "Error [%s]: %.*s\n", err.code, (int)err.message_len, err.message ? err.message : "");
    wp_error_reset(&err);
    return 1;
}
```

> **C++20 RAII alternative:** `#include "webaiprovider/webaiprovider.hpp"` wraps every native handle (`wp::Runtime`, `wp::Account`, `wp::Client`, `wp::CancelToken`, `wp::SseDecoder`, `wp::JspbDecoder`) in move-only RAII classes returning `wp::Result<T>`.

### 2. Python (`webai-provider`)

Both blocking (`WebAIProvider` / `ChatGPTWebAIProvider`) and asynchronous (`AsyncWebAIProvider` / `AsyncChatGPTWebAIProvider`) interfaces support `with` / `async with` automatic cleanup:

```python
import asyncio
from webaiprovider import AsyncChatGPTWebAIProvider, WebAIAccount, WebAIProviderType


async def main() -> None:
    account = WebAIAccount.from_browser(WebAIProviderType.CHATGPT, browser="firefox")

    async with AsyncChatGPTWebAIProvider(account) as provider:
        response = await provider.ask("Hello! Summarize who you are in two sentences.")
        print(response.text)


asyncio.run(main())
```

And synchronously on the caller thread (no hidden background event loop):

```python
from webaiprovider import ChatGPTWebAIProvider, WebAIAccount, WebAIProviderType

account = WebAIAccount.from_cookies(
    WebAIProviderType.CHATGPT,
    {"__Secure-next-auth.session-token": "<your-token>"},
)
with ChatGPTWebAIProvider(account) as provider:
    response = provider.ask("Hello! Briefly introduce yourself.")
    print(response.text)
```

### 3. Rust (`webai-provider`)

Blocking (`Client`):

```rust
use webaiprovider::{
    Account, ChatSendOptions, Client, ProviderType, Runtime, StreamEventKind,
};

fn main() -> webaiprovider::Result<()> {
    let rt = Runtime::new()?;
    let account = Account::from_cookies(
        &rt,
        ProviderType::ChatGPT,
        &[("__Secure-next-auth.session-token", "<your-token>")],
    )?;

    let mut client = Client::create(&rt, &account)?;
    client.open()?;

    let opts = ChatSendOptions::default();
    let timing = client.chats().send_stream("Hello! Briefly introduce yourself.", &opts, |ev| {
        if ev.kind == StreamEventKind::OutputDelta {
            print!("{}", ev.text);
        }
        true // true = continue streaming; false = abort (ErrorKind::Cancelled)
    })?;

    println!("\nCompleted in {:.1} ms", timing.total_ms);
    client.close()?;
    Ok(())
}
```

Asynchronous, runtime-agnostic (`AsyncClient` — works identically in `tokio`, `smol`, `async-std`, `tauri`, etc., with zero crates.io async-runtime dependencies):

```rust
use webaiprovider::{
    Account, AsyncChatSendOptions, AsyncClient, ProviderType, Runtime, StreamEventKind,
};

async fn run() -> webaiprovider::Result<()> {
    let rt = Runtime::new()?;
    let account = Account::from_cookies(
        &rt,
        ProviderType::ChatGPT,
        &[("__Secure-next-auth.session-token", "<your-token>")],
    )?;

    let client = AsyncClient::create(&rt, &account)?;
    client.open().await?;

    let mut stream = client
        .chats()
        .stream("Hello! Briefly introduce yourself.", &AsyncChatSendOptions::default());
    while let Some(item) = stream.next().await {
        let ev = item?;
        if ev.kind == StreamEventKind::OutputDelta {
            print!("{}", ev.text);
        }
    }

    client.close().await?;
    Ok(())
}
```

### 4. Node.js (`webai-provider`)

```js
import { Account, Client, ProviderType, Runtime, StreamEventKind } from "webai-provider";

const runtime = new Runtime(0);
const account = new Account(
  runtime,
  ProviderType.ChatGPT,
  { "__Secure-next-auth.session-token": "<your-token>" },
  { id: "personal" }
);

const client = new Client(runtime, account);
await client.open();
try {
  for await (const ev of client.chats.stream("Hello! Briefly introduce yourself.")) {
    if (ev.kind === StreamEventKind.OutputDelta) {
      process.stdout.write(ev.text);
    }
  }
} finally {
  await client.close();
}
```

[Back to top](#contents)

---

## Core Lifecycle Concepts (`Runtime`, `Account`, `Client`)

Across all four languages, every session separates long-lived infrastructure from per-session connection state:

1. **`Runtime` (`wp_runtime_t` / implicit singleton `_core.Runtime` in Python / `Runtime` in Rust & Node):** Owns the shared `CURLSH*` connection/DNS/TLS session cache and worker pool. Share one `Runtime` across accounts and threads.
2. **`Account` (`wp_account_t` / `WebAIAccount` / `Account`):** Immutable identity binding a provider (`chatgpt`, `claude`, `gemini`, `grok`), cookies, optional `id` / `name`, and `is_active` state. Computing `session_fingerprint()` derives a deterministic SHA-256 hash of cookie identities without exposing secrets.
   - In Python, `WebAIAccount` fields other than `credentials` and `metadata` are immutable, and repeated `WebAIProvider(account)` opens reuse verified session snapshots and model catalogs for **300 seconds** when cookies haven't changed.
3. **`Client` / `Provider` (`wp_client_t` / `WebAIProvider` / `AsyncWebAIProvider` / `Client`):** Owns an active origin session (`CREATED` → `OPENING` → `OPEN` | `OPEN_FAILED` → `CLOSING` → `CLOSED` | `CLOSE_FAILED`).
   - Always close cleanly (`wp_client_close` + `wp_client_destroy`, Python `with`/`async with`, Rust `Drop` after `close()`, Node `try/finally { await client.close(); }`).
   - A `CLOSED` client/provider cannot be re-opened; instantiate a new `Client`/`WebAIProvider` with the same `Account`.

[Back to top](#contents)

---

## Browser Cookie Extraction (`browser-auth` Add-ons)

Browser profile inspection and local cookie decryption live in dedicated optional **browser-auth** libraries so server/mobile builds (`WP_BUILD_ADDONS=OFF`) have zero SQLite or browser dependencies.

### Supported Browsers & OS Notes

Supported browser identifiers: `"chrome"`, `"chromium"`, `"brave"`, `"brave-origin"`, `"edge"` (`"msedge"`), `"vivaldi"`, `"firefox"`, `"zen"`, `"safari"` *(macOS)*. Passing no browser lets the extractor resolve the operating system default browser.

- **Linux:** GNOME Keyring or KWallet must be unlocked so Chromium Safe Storage / Secret Service keys can be read.
- **macOS:** First access may prompt for Keychain permission.
- **Windows / Chromium:** Chrome/Edge may lock the `Cookies` SQLite DB or enable v20 App-Bound Encryption. Close the browser first, use live **CDP extraction** (`cdp_extract_cookies`), use Python's interactive `WebAIAccount.from_login()`, or supply cookies manually via JSON.

### Profiles & Offline Cookie Extraction

#### 1. C (`include/webaiprovider/browser_auth.h`)

```c
#include <stdio.h>
#include "webaiprovider/browser_auth.h"

wp_error_t err;
wp_error_init(&err);

wp_browser_profile_list_t profiles = {0};
if (wp_browser_list_profiles(WP_STR_LIT("firefox"), &profiles, &err) == WP_OK) {
    for (size_t i = 0; i < profiles.count; ++i) {
        printf("Profile: %s -> %s\n", profiles.items[i].name.data, profiles.items[i].path.data);
    }
    wp_browser_profile_list_free(&profiles);
}

wp_browser_cookie_list_t cookies = {0};
if (wp_browser_extract_cookies(WP_PROVIDER_CHATGPT, WP_STR_LIT("firefox"), &cookies, &err) == WP_OK) {
    for (size_t i = 0; i < cookies.count; ++i) {
        printf("Cookie %.*s=%.*s\n",
               (int)cookies.items[i].name.len, cookies.items[i].name.data,
               (int)cookies.items[i].value.len, cookies.items[i].value.data);
    }
    wp_browser_cookie_list_free(&cookies);
}
wp_error_reset(&err);
```

To target a specific profile directory directly, pass it to `wp_browser_extract_cookies_from_profile(provider, browser, profile_dir, &cookies, &err)`.

#### 2. Python (`webai-provider` + `webaiprovider-browser-auth`)

`WebAIAccount.from_browser()` uses the native `webaiprovider_browser_auth` C extension, reads only allowlisted provider domains into an in-memory `MemoryCredentialStore`, and never writes cookie files automatically:

```python
from webaiprovider import WebAIAccount, WebAIProviderType
from webaiprovider.errors import (
    ProfileDatabaseError,
    ProfileKeyringError,
    ProfileSessionNotFoundError,
)
import webaiprovider_browser_auth as browser_auth  # optional direct add-on access

# Inspect profiles directly via optional add-on:
profiles = browser_auth.list_profiles("firefox")

try:
    account = WebAIAccount.from_browser(
        WebAIProviderType.GEMINI,
        browser="chrome",
        profile=None,
        id="personal-gemini",
        name="Chrome Gemini",
    )
except ProfileSessionNotFoundError:
    print("No logged-in Gemini session found in Chrome.")
except ProfileDatabaseError:
    print("Cookie database locked; close Chrome and retry.")
except ProfileKeyringError:
    print("OS keyring is locked.")
```

#### 3. Rust (`webai-provider-browser-auth`)

```rust
use webaiprovider::{Account, ProviderType};
use webaiprovider_browser_auth::prelude::*;

// One-line Account / Client / AsyncClient directly via BrowserAuth traits:
let account = Account::from_browser(ProviderType::ChatGPT, Some("firefox"), None)?;
let client = Client::from_browser(ProviderType::ChatGPT, Some("firefox"), None)?;

// Async (runtime-agnostic):
// let account = Account::from_browser_async(ProviderType::ChatGPT, Some("firefox"), None).await?;
// let async_client = AsyncClient::from_browser_async(ProviderType::ChatGPT, Some("firefox"), None).await?;
```

Also available: `extract_cookies`, `extract_cookies_from_profile`, `list_profiles`, `default_browser`, `from_cdp`, `from_login`, and `Account::from_store` / `Client::from_store` / `AsyncClient::from_store`.

#### 4. Node.js (`webai-provider` & `@webai-provider/browser-auth`)

```js
import { Account, ProviderType, WebAIProvider } from "webai-provider";

// One-line Account or opened WebAIProvider (lazily loads @webai-provider/browser-auth):
const account = await Account.fromBrowser(ProviderType.ChatGPT, { browser: "firefox" });
await using provider = await WebAIProvider.fromBrowser(ProviderType.ChatGPT, { browser: "firefox" });
```

Also exported: `Account.fromCookies`, `Account.fromStore`, `Account.fromCdp`, `Account.fromLogin`, `Account.defaultBrowser`, and matching `WebAIProvider.fromStore` / `fromCdp` / `fromLogin`.

### Live CDP Extraction & Interactive Login

When Chromium encrypts cookies on disk (such as Windows v20 App-Bound Encryption), start Chromium with `--remote-debugging-port=9222` (loopback only!) and extract live cookies via Chrome DevTools Protocol WebSocket (reusing native core `wp_ws_*` transport), OR launch native interactive browser login across any language:

- **C (`browser_auth.h`):**
  ```c
  /* Extract cookies directly into an initialized wp_account_t*: */
  wp_account_t *acc = NULL;
  wp_browser_account_from_cdp(rt, WP_PROVIDER_CHATGPT, WP_STR_LIT("http://127.0.0.1:9222"),
                              10000, cancel_tok, NULL, &acc, &err);
  wp_browser_account_from_login(rt, WP_PROVIDER_CHATGPT, WP_STR_LIT("chrome"), WP_STR_LIT(""),
                                120000, 0, cancel_tok, NULL, &acc, &err);
  ```
- **Python (`webai-provider` & `webaiprovider-browser-auth`):**
  - `WebAIAccount.from_login(WebAIProviderType.CHATGPT, timeout=300.0)` opens interactive browser login and returns an account directly.
  - `WebAIAccount.from_cdp(WebAIProviderType.CHATGPT, "http://127.0.0.1:9222")` extracts live CDP cookies into a `WebAIAccount`.
- **Rust (`webai-provider-browser-auth`):**
  ```rust
  use webaiprovider_browser_auth::prelude::*;

  let acc = Account::from_cdp(ProviderType::ChatGPT, "http://127.0.0.1:9222", 10_000, None)?;
  let client = Client::from_login(ProviderType::ChatGPT, Some("chrome"), None, 120_000, false)?;
  // Async (runtime-agnostic):
  // let async_client = AsyncClient::from_login_async(ProviderType::ChatGPT, Some("chrome"), None, 120_000, false).await?;
  ```
- **Node.js (`webai-provider` & `@webai-provider/browser-auth`):**
  ```js
  const acc = await Account.fromCdp(ProviderType.ChatGPT, "http://127.0.0.1:9222");
  await using provider = await WebAIProvider.fromLogin(ProviderType.ChatGPT, { browser: "chrome" });
  ```

[Back to top](#contents)

---

## Direct Cookies, Policies, and Credential Stores

### Cookie Validation & Required Keys

Every language validates cookie maps against each provider's canonical origin policy before creating or opening a session:

- **C:** `wp_cookie_policy_get(provider, &info, &err)` and `wp_cookie_policy_validate(provider, &kv_list, &err)`
- **Python:** `WebAIAccount.from_cookies(provider, cookies_or_path, id=..., name=...)` *(uses `from_cookies` validation + `_core.cookie_policy_validate` where loaded)*
- **Rust:** `cookie_policy_info(provider)` and `cookie_policy_validate(provider, &pairs)`
- **Node.js:** `cookiePolicyInfo(provider)` and `cookiePolicyValidate(provider, cookieRecord)`

| Provider | Primary Session Cookie |
| --- | --- |
| **ChatGPT** | `__Secure-next-auth.session-token` |
| **Claude** | `sessionKey` |
| **Gemini** | `__Secure-1PSID` |
| **Grok** | `sso` *(or `sso-rw`)* |

- **ChatGPT:** Accepts `__Secure-authjs.session-token` as an alternative session key; supporting cookies include `__Host-next-auth.csrf-token`, `oai-did`, `__cf_bm`, and `cf_clearance`.
- **Claude:** Supporting cookies include `lastActiveOrg`, `anthropic-device-id`, `__cf_bm`, and `cf_clearance`.
- **Gemini:** Supporting cookies include `OSID`, `__Secure-OSID`, `__Secure-1PSIDTS`, `__Secure-1PSIDCC`, `SID`, and `SIDCC`.
- **Grok:** Supporting cookies include `sso-rw`, `__cf_bm`, and `cf_clearance`.

### Python `CredentialStore` (`FileCredentialStore` / `MemoryCredentialStore`)

In Python, `account.store()` returns the backing `CredentialStore` (`FileCredentialStore` or `MemoryCredentialStore`). When providers rotate cookies mid-session (such as Gemini `RotateCookies`), a `FileCredentialStore` persists the refreshed tokens atomically (`0o600` temp file + `os.fsync` + atomic rename, max 1 MiB):

```python
from pathlib import Path
from webaiprovider import FileCredentialStore, WebAIAccount, WebAIProviderType

store = FileCredentialStore(Path.home() / ".config" / "myapp" / "gemini.json")
if not store.exists():
    browser_acc = WebAIAccount.from_browser(WebAIProviderType.GEMINI)
    store.save(browser_acc.store().load())

account = WebAIAccount.from_cookies(WebAIProviderType.GEMINI, store, id="gemini-local")
```

For databases or encrypted vaults, pass any object implementing the `CredentialStore` protocol (`load() -> dict`, `save(value: dict) -> None`, `exists() -> bool`, `delete() -> None`) as `WebAIAccount(id, provider, credentials=...)`.

[Back to top](#contents)

---

## Session Inspection & Verification (`session_status`, `authenticate`, `forget_session`)

- **All 4 languages (`Client`):**
  - Check local lifecycle state: `wp_client_lifecycle_state(client)` *(C)*, `provider.lifecycle_state` *(Python)*, `client.lifecycle_state()` *(Rust)*, `client.lifecycleState()` *(Node.js)*.
  - Check negotiated capability flags: `wp_client_has_capability(client, WP_CAP_...)` *(C)*, `Capability.WEB_SEARCH in provider.capabilities` *(Python)*, `client.has_capability(Capability::WebSearch)` *(Rust)*, `client.hasCapability(Capability.WebSearch)` *(Node.js)*.
- **Python High-Level Session Actions:**
  - `provider.session_status() -> SessionStatus`: Returns locally cached state (`UNKNOWN` does not prove invalid credentials).
  - `provider.authenticate() -> SessionStatus`: Actively verifies session validity against the remote origin and clears internal model/session caches.
  - `provider.forget_session() -> SessionStatus`: Deletes stored cookies (`store().delete()`) and clears in-memory session caches.

[Back to top](#contents)

---

[← Documentation Map](README.md) · **Next:** [02 · Chats, Responses, and Streaming →](chats-and-streaming.md)
