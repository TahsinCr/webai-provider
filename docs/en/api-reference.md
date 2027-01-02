[← Previous: 07 · Audio and Speech-to-Text](audio-and-transcription.md) · [Documentation Map](README.md) · [Next: 09 · Native Core Architecture →](native-core.md)

# 08 · Multi-Language API Reference (v3.3.8)

Complete API reference organized by functional domain. Within every domain, interfaces are grouped consistently (**C (`C99 ABI` & `C++20`), Python (`webai-provider`), Rust (`webai-provider`), Node.js (`webai-provider`)**), followed by the optional **`browser-auth`** add-ons.

---

## Contents

- [Version & Core Runtime (`Runtime` / `CancelToken` / `Allocator`)](#version--core-runtime-runtime--canceltoken--allocator)
- [Accounts, Cookies & Policies](#accounts-cookies--policies)
- [Browser Auth Add-ons (`browser-auth`)](#browser-auth-add-ons-browser-auth)
- [Client & Provider Sessions](#client--provider-sessions)
- [Chats, Streaming & Branching](#chats-streaming--branching)
- [Python Collection & Rich Message Models](#python-collection--rich-message-models)
- [Models & Projects](#models--projects)
- [Tools & Deep Research](#tools--deep-research)
- [Audio & Speech-to-Text](#audio--speech-to-text)
- [Transport, WebSockets, Frame Decoders, LZ4 & Sentinel](#transport-websockets-frame-decoders-lz4--sentinel)
- [Errors & Status Codes](#errors--status-codes)

---

## Version & Core Runtime (`Runtime` / `CancelToken` / `Allocator`)

### 1. C (`include/webaiprovider/abi.h` & `webaiprovider.h`)

- **Versioning:** `WP_VERSION_STRING` (`"3.3.8"`), `WP_ABI_VERSION` (`0x30000`), `wp_abi_is_compatible(wp_abi_version())`, `wp_abi_version() -> uint32_t`, `wp_version_string() -> const char*`
- **Views & Owned Buffers:** `wp_str_view_t`, `wp_bytes_view_t`, `wp_owned_str_t`, `wp_owned_bytes_t`, `wp_kv_t`, `wp_kv_list_t`, `wp_owned_kv_list_t`, `wp_owned_str_free()`, `wp_owned_bytes_free()`
- **Allocator:** `wp_allocator_t` *(custom `alloc`, `realloc`, `free`, `userdata`)*
- **Runtime:** `wp_runtime_options_t`, `wp_runtime_options_init(&opts)`, `wp_runtime_create(&opts, &rt, &err)`, `wp_runtime_destroy(rt)`
- **Cancellation:** `wp_cancel_token_create(alloc, &tok, &err)`, `wp_cancel_token_create_child(parent, alloc, &child, &err)`, `wp_cancel_token_cancel(tok)`, `wp_cancel_token_is_cancelled(tok)`, `wp_cancel_token_destroy(tok)`
- **C++20 RAII (`include/webaiprovider/webaiprovider.hpp`):** `wp::Runtime`, `wp::CancelToken`, `wp::Account`, `wp::Client`, `wp::SseDecoder`, `wp::JspbDecoder`, `wp::Result<T>`, `wp::Error`

#### Core ABI contract

Product releases and the native ABI advance independently. Before passing records, C callers should check `wp_abi_is_compatible(wp_abi_version())`. The loaded major must match and its minor must be at least the header minor. Patches preserve compatibility. The C++ runtime factory reports a mismatch, and the CPython and Node bridges reject an incompatible core at module initialization. Rust checks the linked archive once at runtime or error guard construction and panics on an incompatible major. Raw FFI users must check the version themselves.

- Initialize options with the corresponding `*_init` function using full-size storage. Runtime, operation, SSE and JSPB creation accept a larger input record and read only the known prefix. Other size checks remain specific to each interface. Never pass a smaller allocation to an initializer.
- Views, owned buffers, embedded records and array elements keep a fixed layout for this major. Adding a size field to a view or extending an attachment element would change calling conventions or array stride. Incompatible changes require a new ABI major and rebuilt bindings.
- Zero-initialize owned outputs. Release them through their matching `wp_owned_*_free` function before discarding them. Keep allocator context alive through the last release. Use `wp_error_init` before first use and `wp_error_reset` after consuming an error.
- Copy borrowed callback data before returning if needed later. Unsubscribe before releasing userdata. Unsubscribe drains callbacks on other threads and skips pending entries. A callback removing itself must keep its own data alive until it returns. Avoid circular waits between callbacks. Keep handles alive for outstanding API calls and serialize destruction with those calls.

For an offline check on Linux x86-64, run `build/release/test_c_abi --abi-only` and `python3 tests/check_core_abi.py build/release/libwebaiprovider.so`. Review snapshot changes against the public headers before updating the expected file.

### 2. Python (`webai-provider`)

- **Core C99 Accelerator:** Managed lazily by `webaiprovider._native_bridge` (`has_native_core()`, `default_runtime()` via `webaiprovider._core`)
- **Timing & Diagnostics (`webaiprovider.core.timing`):** `SendTiming(provider_id="unknown")`, `use_send_timing(timing)`, `current_send_timing()`
- **Operations:** Cooperative cancellation handled on `MessageOperation.cancel()` / `AsyncMessageOperation.cancel()`

### 3. Rust (`webai-provider`)

- **Versioning:** `abi_version() -> u32`, `version_string() -> &'static str`
- **Runtime:** `Runtime::new() -> Result<Self>`, `Runtime::with_worker_threads(worker_threads: u32) -> Result<Self>` *(`Clone + Send + Sync`)*
- **Cancellation:** `CancelToken::new()`, `child() -> Result<CancelToken>`, `cancel()`, `is_cancelled() -> bool`, `raw() -> *mut sys::wp_cancel_token_t` *(`Clone + Send + Sync`)*
- **Runtime-Agnostic Helper:** `spawn_c_task(cancel_on_drop: Option<CancelToken>, work) -> impl Future<Output = Result<T>> + Send + 'static`
- **Raw ABI module:** `webaiprovider::sys` *(all `wp_*` types and functions)*

### 4. Node.js (`webai-provider`)

- **Versioning:** `abiVersion(): number`, `versionString(): string`
- **Runtime:** `new Runtime(workerThreads?: number)`
- **Cancellation:** `new CancelToken()`, `.child(): CancelToken`, `.cancel(): void`, `.isCancelled(): boolean`

[Back to top](#contents)

---

## Accounts, Cookies & Policies

### 1. C (`C99 ABI`)

- `wp_provider_type_t`: `WP_PROVIDER_UNKNOWN (0)`, `WP_PROVIDER_CHATGPT (1)`, `WP_PROVIDER_CLAUDE (2)`, `WP_PROVIDER_GEMINI (3)`, `WP_PROVIDER_GROK (4)`
- `wp_provider_type_parse(str, &out)` · `wp_provider_type_name(provider) -> wp_str_view_t`
- `wp_cookie_policy_get(provider, &wp_cookie_policy_info_t, &err)` · `wp_cookie_policy_validate(provider, &wp_kv_list_t, &err)`
- `wp_account_options_t` · `wp_account_options_init(&opts)` · `wp_account_create(rt, &opts, &acc, &err)` · `wp_account_destroy(acc)`
- Inspection: `wp_account_provider(acc)`, `wp_account_id(acc)`, `wp_account_name(acc)`, `wp_account_session_fingerprint(acc, &wp_owned_str_t, &err)`

### 2. Python (`webai-provider`)

- `WebAIProviderType`: `CHATGPT = "chatgpt"`, `CLAUDE = "claude"`, `GEMINI = "gemini"`, `GROK = "grok"` (`WebAIProviderType.parse(value)`)
- `WebAIAccount(id, provider, credentials, capabilities=(), metadata={}, name=None, is_active=True)`:
  - `WebAIAccount.from_cookies(provider, cookies, *, id=None, name=None) -> WebAIAccount`
  - `WebAIAccount.fingerprint_for(provider, data) -> str | None`
  - `account.session_fingerprint() -> str | None` · `account.same_session(other) -> bool` · `account.store() -> CredentialStore`
- `CredentialStore` *(Protocol)*: `load() -> dict`, `save(value) -> None`, `exists() -> bool`, `delete() -> None`
- `FileCredentialStore(path)` *(max 1 MiB, atomic `0o600`)* · `MemoryCredentialStore(initial=None)`

### 3. Rust (`webai-provider`)

- `ProviderType`: `ChatGPT`, `Claude`, `Gemini`, `Grok` *(implements `FromStr` and `as_str()`)*
- `cookie_policy_info(provider) -> Result<CookiePolicyInfo>` · `cookie_policy_validate(provider, cookies: &[(&str, &str)]) -> Result<()>`
- `AccountOptions<'a> { id, name, is_active }`
- `Account::from_cookies(runtime, provider, cookies)` · `Account::with_options(runtime, provider, cookies, options)`
- `.provider() -> Option<ProviderType>` · `.id() -> String` · `.name() -> String` · `.session_fingerprint() -> Result<String>`

### 4. Node.js (`webai-provider`)

- `ProviderType`: `Unknown`, `ChatGPT`, `Claude`, `Gemini`, `Grok`
- `cookiePolicyInfo(provider)` · `cookiePolicyValidate(provider, cookies)`
- `new Account(runtime, provider, cookies, options?: { id?: string; name?: string; isActive?: boolean })`
- `.id: string` · `.provider: number` · `.sessionFingerprint(): string`

[Back to top](#contents)

---

## Browser Auth Add-ons (`browser-auth`)

All desktop browser extraction functions are cleanly isolated outside core for mobile/server stripping (`WP_BUILD_ADDONS=OFF`):

### 1. C (`include/webaiprovider/browser_auth.h`)

- `WP_BROWSER_AUTH_ABI_VERSION` (`1u`) · `wp_browser_auth_abi_version()`
- Structs: `wp_browser_profile_t`, `wp_browser_profile_list_t`, `wp_browser_cookie_entry_t`, `wp_browser_cookie_list_t`
- `wp_browser_list_profiles(browser, &out_profiles, &err)` · `wp_browser_profile_list_free(&list)`
- `wp_browser_extract_cookies(provider, browser, &out_cookies, &err)` · `wp_browser_extract_cookies_from_profile(provider, browser, profile_dir, &out_cookies, &err)`
- `wp_browser_cdp_extract_cookies(rt, provider, cdp_http_url, timeout_ms, cancel_token, alloc, &out_cookies, &err)`
- `wp_browser_login_interactive(rt, provider, browser_selector, profile_id, timeout_ms, headless, cancel_token, alloc, &out_cookies, &err)`
- One-shot `wp_account_t*` builders: `wp_browser_account_from_browser(...)`, `wp_browser_account_from_cdp(...)`, `wp_browser_account_from_login(...)`
- `wp_browser_cookie_list_free(&list)`

### 2. Python (`webai-provider` & `webaiprovider-browser-auth`)

- High-level `WebAIAccount` helpers:
  - `WebAIAccount.from_browser(provider, *, browser=None, profile=None, id=None, name=None)`
  - `WebAIAccount.from_cdp(provider, cdp_url, *, timeout=10.0, id=None, name=None)`
  - `WebAIAccount.from_login(provider, *, browser=None, timeout=300.0, id=None, name=None)`
  - `WebAIAccount.from_store(provider, store, *, id=None, name=None)`
  - `WebAIAccount.default_browser() -> str | None`
- Optional add-on package `webaiprovider_browser_auth`:
  - `has_native_addon() -> bool`, `abi_version() -> int`
  - `BrowserProfile`, `BrowserCookie`
  - `list_profiles(browser=None)`, `extract_cookies(provider, browser=None)`, `extract_cookies_from_profile(provider, browser, profile_dir)`, `cdp_extract_cookies(provider, cdp_http_url, timeout_ms=10000)`

### 3. Rust (`webai-provider-browser-auth`)

- `abi_version() -> u32`
- Structs: `BrowserProfile { family, browser, id, name, cookies_path, key_file_path }`, `BrowserCookie { name, value, domain, path, expires_unix, secure }`
- **Sync:** `list_profiles(Option<&str>)`, `extract_cookies(ProviderType, Option<&str>, Option<&str>)`, `extract_cookies_from_profile(ProviderType, &str, &str, Option<&str>)`, `cdp_extract_cookies(&Runtime, ProviderType, &str, u32, Option<&CancelToken>)`, `login_interactive(&Runtime, ProviderType, Option<&str>, Option<&str>, u32, bool, Option<&CancelToken>)`
- Extension traits (`use webaiprovider_browser_auth::prelude::*;`):
  - `BrowserAccountExt` on `Account`: `default_browser()`, `from_browser`, `from_browser_with_runtime`, `from_cdp`, `from_login` (plus `_async` variants)
  - `BrowserProviderExt` on `WebAIProvider<P>` & `BrowserAsyncProviderExt` on `AsyncWebAIProvider<P>`: `from_browser`, `from_cdp`, `from_login`, `from_*_async` (alongside core `Account::{from_shared_cookies,from_store,from_file}`)

### 4. Node.js (`@webai-provider/browser-auth`)

- `abiVersion(): number`
- Types: `BrowserProfile`, `BrowserCookie`
- `listProfiles(browserSelector?: string): Promise<BrowserProfile[]>`
- `extractCookies(provider: number | string, browserSelector?: string, profileId?: string): Promise<BrowserCookie[]>`
- `extractCookiesFromProfile(provider: number | string, family: string, cookiesPath: string, keyFilePath?: string): Promise<BrowserCookie[]>`
- `cdpExtractCookies(provider: number | string, cdpHttpUrl: string, timeoutMs?: number): Promise<BrowserCookie[]>`
- `loginInteractive(provider: number | string, options?: LoginInteractiveOptions): Promise<BrowserCookie[]>`
- One-line factories directly on core `Account` and `WebAIProvider` (lazily requiring `@webai-provider/browser-auth`): `Account.from{Cookies,Store,Browser,Cdp,Login}`, `Account.defaultBrowser()`, `WebAIProvider.from{Store,Browser,Cdp,Login}`

[Back to top](#contents)

---

## Client & Provider Sessions

### 1. C (`C99 ABI`)

- `wp_client_options_t` *(contains `wp_transport_config_t transport`, `origin_override`)* · `wp_client_options_init(&opts)`
- `wp_client_create(rt, account, &opts, &client, &err)` · `wp_client_open(client, &err)` · `wp_client_close(client, &err)` · `wp_client_destroy(client)`
- `wp_client_lifecycle_state(client)` · `wp_client_provider(client)` · `wp_client_capabilities(client) -> uint64_t` · `wp_client_has_capability(client, wp_capability_t) -> int`
- `wp_lifecycle_state_name(state)` · `wp_capability_name(cap)`

### 2. Python (`webai-provider`)

| Sync / Async Class Pair | Provider | Extra Parameters |
| --- | --- | --- |
| `WebAIProvider` / `AsyncWebAIProvider` | Auto-dispatch | `(account, *, type=None, transport=None)` |
| `ChatGPTWebAIProvider` / `AsyncChatGPTWebAIProvider` | ChatGPT | `session=None`, `client_factory=None` |
| `ClaudeWebAIProvider` / `AsyncClaudeWebAIProvider` | Claude | Base options only |
| `GeminiWebAIProvider` / `AsyncGeminiWebAIProvider` | Gemini | `client_factory=None`, `notebooks=None` |
| `GrokWebAIProvider` / `AsyncGrokWebAIProvider` | Grok | `client_factory=None` |

- **Shared Constructor Parameters:** `(account, *, type=None, transport=None)`.
- **Provider-Specific Constructor Additions:**
  - `ChatGPT*`: `session: BrowserSession | None = None`, `client_factory=None`
  - `Gemini*`: `client_factory=None`, `notebooks: GeminiNotebooks | AsyncGeminiNotebooks | None = None`
  - `Grok*`: `client_factory=None`

- Properties: `id`, `type`, `account_id`, `provider`, `account`, `capabilities`, `opened`, `closing`, `closed`, `lifecycle_state`, `chats`, `projects`, `models`, `audio`, `events`, `hooks`, `transport`
- Lifecycle & Actions: `open()`, `close()`, `ask(prompt, *, model=None, attachments=None) -> Response`, `authenticate() -> SessionStatus`, `session_status() -> SessionStatus`, `forget_session() -> SessionStatus`, `attachment_policy()`, `upload_file(path)`, `conversation_attachment_count(conversation_id)`, `project_options()`, `update_project(project)`

### 3. Rust (`webai-provider`)

- **Sync (`WebAIProvider<P>` — `Send + Sync`):** `ProviderOptions`, `WebAIProvider::create(account, opts)`, `ChatGPTWebAIProvider` / `ClaudeWebAIProvider` / `GeminiWebAIProvider` / `GrokWebAIProvider`, `open()`, `close()`, `lifecycle_state()`, `provider()`, `capability_mask()`, `has_capability(Capability)`, sub-views `.chats()`, `.models()`, `.projects()`, `.audio()`, `.research()`
- **Async (`AsyncWebAIProvider<P>` — `Clone + Send + Sync + 'static`, runtime-agnostic A2 reactor):** `AsyncWebAIProvider::create(account, opts)`, `AsyncChatGPTWebAIProvider` / `AsyncClaudeWebAIProvider` / `AsyncGeminiWebAIProvider` / `AsyncGrokWebAIProvider`, `open().await`, `close().await`, sub-views returning `'static` futures / `AsyncMessageOperation`: `.chats()`, `.models()`, `.projects()`, `.audio()`, `.research()`

### 4. Node.js (`webai-provider`)

- `WebAIProvider.create(provider, cookies, options?)` / `WebAIProvider.open(...)` / `ChatGPTWebAIProvider` / `ClaudeWebAIProvider` / `GeminiWebAIProvider` / `GrokWebAIProvider` (public `Client` removed)
- `await client.open()` · `await client.close()`
- `lifecycleState()` · `provider()` · `hasCapability(cap)`
- Sub-views: `.chats`, `.models`, `.projects`, `.audio`, `.research`

### Shared Enums (`Capability` & `LifecycleState`)

- **`LifecycleState`:** `Created (0)`, `Opening (1)`, `Open (2)`, `OpenFailed (3)`, `Closing (4)`, `Closed (5)`, `CloseFailed (6)`
- **`Capability`:** `Chat (1)`, `Temporary (2)`, `History (3)`, `Rename (4)`, `Delete (5)`, `Auth (6)`, `Attachments (7)`, `Resources (8)`, `Projects (9)`, `ProjectCreate (10)`, `ProjectUpdate (11)`, `ProjectDelete (12)`, `ProjectMembership (13)`, `Models (14)`, `Effort (15)`, `MessageEdit (16)`, `MessageRetry (17)`, `ChatBranch (18)`, `WebSearch (19)`, `ImageGeneration (20)`, `DeepResearch (21)`, `Transcribe (22)`

[Back to top](#contents)

---

## Chats, Streaming & Branching

### 1. C (`C99 ABI`)

- `wp_chat_send_options_t` (`prompt`, `chat_id`, `model`, `effort`, `tool`, `tool_timeout_ms`, `temporary`, `cancel_token`, `action`, `target_message_id`, `attachments`, `attachment_count`, `project_id`) · `wp_chat_send_options_init(&opts)`
- `wp_account_verify(client, &out_json, &err)` · `wp_chats_prepare(client, chat_id, &out_json, &err)`
- `wp_chats_send_stream(client, &opts, cb, userdata, &timing_out, &err)`
- `wp_chats_list_page(client, cursor, limit, &out_json, &err)`
- `wp_chats_get(client, chat_id, &out_json, &err)`
- `wp_chats_rename(client, chat_id, title, &err)`
- `wp_chats_delete(client, chat_id, &err)`
- `wp_chats_branch(client, chat_id, message_id, &out_json, &err)`
- `wp_chats_move_to_project(client, chat_id, project_id, &err)` · `wp_chats_download_resource(client, chat_id, uri, &out_bytes, &out_mime, &err)`
- `wp_stream_event_t` (`kind`, `operation_state`, `part_id`, `text`, `metadata_json`, `research_status`) · `wp_timing_snapshot_t`

### 2. Python (`webai-provider`)

- **`ChatsCollection` / `AsyncChatsCollection`:** `create(title="New Chat", *, project=None, temporary=False)`, `get(item_id, /, *, include_projects=False, metadata_only=False)`, `get_with_responses(item_id, /, *, limit=50, include_projects=False)`, `list(predicate=None, *, limit=50, include_projects=False)`, `update(chat, *, title=None)`, `delete(chat)`, plus `first()`, `last()`, `single()`, `find()`, `search()`
- **`Chat` / `AsyncChat`:** `ask(...)`, `stream(...)`, `prepare()`, `get(item_id)`, `rename(title)`, `delete()`, `download(target)`, `branch(message_id, *, title=None)` *(ChatGPT/Gemini)*, `move_to(project)` *(ChatGPT/Claude/Grok)*
- **`MessageOperation` / `AsyncMessageOperation`:** `stream()`, `wait()`, `start()`, `wait_for(event_kind, *, timeout=None, after=None)`, `cancel()`, `state`, `response`, `hook_results`
- **`OperationHooks` / `AsyncOperationHooks`:** `on()`, `add()`, `before()`, `on_success()`, `on_error()`, `on_cancelled()`, `on_finally()`
- **`EventBus` / `AsyncEventBus`:** `subscribe(callback, *, event_filter=None, event_type=None, predicate=None, routing_key=None, once=False, times=None, replay=0)` · `EventFilter` · `EventEnvelope`

### 3. Rust (`webai-provider`)

- **Sync:** `WebAIProvider::from_cookies`, `verify_account()`, `ChatSendOptions`, `provider.chats()` (`prepare`, `send`, `send_stream`, `list_page`, `list_chats`, `get`, `rename`, `delete`, `branch`, `move_to_project`, `download_resource`), `AttachmentInput`, `Response`, `ChatHandle`, `StreamEvent`, `StreamEventKind`, `OperationState`, `TimingSnapshot`
- **Async (runtime-agnostic A2 reactor):** `AsyncWebAIProvider::from_cookies`, `verify_account().await`, `async_provider.chats()`:
  - `stream(prompt, &AsyncChatSendOptions) -> ChatStream` (`next().await`, `collect_text().await`, `finish().await`, `try_next()`, `cancel()`, `timing()`, auto-cancels on `Drop`)
  - `prepare`, `send_stream`, `list_page`, `list_chats`, `get`, `rename`, `delete`, `branch`, `move_to_project`, `download_resource`

### 4. Node.js (`webai-provider`)

- `WebAIProvider` (`EventEmitter` hooks: `open`, `send`, `event`, `error`, `close`; `Symbol.asyncDispose`; `verifyAccount()`):
  - `chats.{send, stream, edit, retry, chat, prepare, get, list, rename, delete, branch, moveToProject, download}`
  - Supports `ChatSendOptions`: `chatId`, `model`, `effort`, `tool`, `toolTimeoutMs`, `temporary`, `cancelToken`, `signal` (`AbortSignal`), `action`, `targetMessageId`, `projectId`, `attachments`
- Low-level `client.chats`: `sendStream`, `stream`, `listPage`, `prepare`, `get`, `rename`, `delete`, `branch`, `moveToProject`, `downloadResource`

[Back to top](#contents)

---

## Shared messages and resource queries

The examples take an open client or provider. Each operation sends once, on first use. Replacing one output or thinking part leaves its siblings in first-seen order. Nonempty parts in each channel are joined with a newline. The original events and timing remain available.

```rust
use webaiprovider::{AsyncWebAIProvider, Result, StreamEventKind, WebAIProvider};

fn blocking(client: &Client) -> Result<()> {
    let chat = client.chats().chat("chat-id");
    let op = chat.send("Summarize").operation()?;
    let response = op.stream(|event| println!("{:?}", event.kind))?;
    assert!(std::sync::Arc::ptr_eq(&response, &op.wait()?));
    Ok(())
}

async fn asynchronous(client: &AsyncWebAIProvider) -> Result<()> {
    let project = client.projects().project("project-id");
    let op = project.ask("Summarize")?;
    let first = op.wait_for_timeout(
        StreamEventKind::OutputDelta, std::time::Duration::from_secs(30)
    ).await?;
    let response = op.wait().await?;
    println!("{first:?} {}", response.text);
    Ok(())
}
```

```js
async function summarize(provider) {
  const chat = await provider.chats.find("Notes", { exact: true, limit: 1 });
  if (!chat) return null;
  const operation = chat.ask("Summarize").addHook({
    onFinally(state) { console.log(state); }
  });
  try {
    for await (const event of operation) console.log(event.kind);
    return await operation.wait();
  } finally {
    operation.cancel();
  }
}
```

| Python concept | Rust | Node.js |
| --- | --- | --- |
| `Chat.ask` and `MessageOperation` | `chat.ask(text)?` or `send(text).operation()?`. Blocking `stream(callback)` runs on the first caller's thread. `AsyncMessageOperation` provides `stream().next().await` and `wait_for(kind).await`. | `chat.ask(text, options)` or `chat.responses.create(text, options)`. Use `start()`, `wait()`, `stream()` or `waitFor(kind, { after, timeoutMs, signal })`. The offset is an exclusive zero-based event index. |
| Message history and actions | `chat.responses()?` returns a snapshot. `messages` includes both roles. `list()` iterates assistant replies. Use `get(id)`, then `message.edit(&chat, text)?` or `retry(&chat)?`. Async variants use `edit_async` and `retry_async`. | `chat.messages` reads the current snapshot. `chat.responses.history()` fetches fresh history. A bound message supports `edit` and `retry` with a remote ID. `responses.list()` contains completed local operations. `delete(message)` discards an unsent draft. `clear()` releases finished operations from local history. |
| Chat and project collections | `client.chats().list(100)?` and `client.projects().list(100)?` follow cursors up to the limit. Use standard iterator queries on the returned vectors. Async methods accept the same arguments. | `provider.chats`, `provider.projects` and `project.chats` keep one-page `list()` and add `iterate`, `all`, `first`, `last`, `single`, `find` and `search`. Defaults are 50 matches and 50 rows per page. `single` reads up to two matches and rejects ambiguity. |
| Project resources | `client.projects().project(id)` binds `get`, `rename`, `set_instructions`, `chats(limit)`, `ask`, `attachments`, `upload`, `delete_attachment` and `delete`. | A project exposes `ask`, `rename`, `setInstructions`, `chats`, `attachments`, `update` and `delete`. |

Use `response.parts()` in Rust or `response.parts` in Node.js to read text, thinking and tool parts in order. Rust `response.retry(&chat)?` and `response.branch(&chat)?` take a chat handle. Their async counterparts are `retry_async` and `branch_async`. Node.js binds `response.retry()` and `response.branch()` when a chat ID is available. Edit and retry also remain available on chat handles and send builders.

A missing stage yields `None` or `null` after success. Errors propagate to waiters and cursors after buffered events. Dropping one async waiter or closing one iterator leaves other observers running. Use `cancel()` to stop the shared send. The last Rust async owner cancels unfinished work. Node's `provider.close()` cancels its running operations. Shared operations retain the event history for replay. Use the existing low-level stream APIs for incremental consumption without replay.

### Operation hooks, stage deadlines and streaming

Register callbacks before the first waiter. Rust accepts `op.add_hook(hook)?` for a type implementing `OperationHook`. Node.js accepts `op.addHook({ before, onEvent, onSuccess, onError, onCancelled, onFinally })` and awaits asynchronous callbacks in order. Rust uses the corresponding snake_case methods on the sending thread. A failing before hook prevents dispatch. Later hook failures are recorded in `hook_errors()` or `hookErrors`. Waiting on an operation inside its own callback fails immediately. Keep hooks short and avoid capturing a strong reference to an unstarted Rust operation.

A blocking Rust stage wait needs a thread scope so the borrowed client stays alive. `op.wait_for(scope, kind, timeout)` starts one scoped worker. The timeout only ends that wait. Exiting the scope joins the worker, so call `op.cancel()` if abandoning an unfinished send. Regular `wait()` and `stream(callback)` still use the caller's thread on first use. The async variant is `op.wait_for_timeout(kind, duration).await`. Timed async waits occupy a worker until completion, timeout or detachment.

Node 3.2.0 chat and batch transcription iterators pause the producer at 64 unread events across the native and JS queues. Reading 16 events returns 16 slots. The worker never occupies the shared libuv pool while waiting for a reader.

### Collections, artifacts and research

- Rust `chats().list_with_projects(limit)` traverses pages serially. Node `chats.allWithProjects({ limit, projectLimit, pageSize, concurrency, signal })` processes up to four project lists concurrently. Both keep top-level order, merge duplicate IDs with project data and default to scanning at most `max(4, limit)` projects. Node defaults to 50 chat results. Repeated cursors and page counts above 500 in the aggregate query raise errors. Stopping traversal prevents later requests. An in-flight native list call runs to completion.
- Read normalized `source_details()` and `artifact_details()` in Rust or `sourceDetails` and `artifactDetails` in Node. The original event arrays remain intact. `read_bytes()` and `read_text()` in Rust and `readBytes()` and `readText()` in Node use inline content only. `save(path)` requires an explicit, unused path. Remote resources require a separate chat download.
- Use `response.research_session()` or `response.research` to obtain a snapshot. Rust `research().wait(session, interval, timeout, token)` and Node `research.wait(session, { intervalMs, timeoutMs, signal })` poll only planning and running sessions. They return at approval, pause or terminal status. Approval and remote cancellation remain explicit calls. Rust checks deadlines between requests and uses the existing transport timeout for an active request. Node signals the active request when the deadline expires.

### Local queries and inline references

Node `chat.responses` searches completed local replies by text or message ID. Use `list({ predicate, limit })`, `get(id)`, `first`, `last`, `single`, `find` or `search`. Call `history()` separately for remote messages. For response, chat and project searches choose at most one of `exact`, `startsWith` or `endsWith`. With `find`, `last` selects the last match within the query limit, and `single` checks for ambiguity. Rust `Responses::search` yields assistant messages in history order. `single(predicate)` rejects ambiguous results. Matching uses Unicode lowercase, which can differ from Python case folding.

```rust
use webaiprovider::{MatchMode, Responses};

fn recent(history: &Responses) -> Option<&str> {
    history.search("report", MatchMode::StartsWith)
        .next_back().map(|message| message.text.as_str())
}
```

```js
function recent(chat) {
  return chat.responses.find("report", { startsWith: true, last: true });
}
```

Python's generic source reader processes structured citations. Its Markdown file reader requires an explicit rule. Rust and Node also scan the final assembled output for inline links and images. Structured references take precedence, then unique links follow text order. Supported cases include nested labels, escaped punctuation, balanced parentheses, angle-delimited targets without spaces and optional titles. Single-line inline code and fenced code blocks are skipped. The scanner does not resolve reference definitions, multiline links or HTML. It accepts up to 16 nested parentheses in a target. Labels are cleaned and limited to 200 characters. A link without a label uses the URL or decoded sandbox filename. No link is opened.

### 3.2.0 migration and scope

Rebuild the Node addon and link the matching core. The C ABI stays at 1.0.0 and existing immediate sends keep their original return types. Use `ask` for a lazy send. An iterator limits unread **events**, so a single large payload may still be expensive. Each bounded Node iterator owns one native thread per running stream. Finish iteration or use `return()`, an abort signal or client close. Callback sends use a separate path. The live duplex `audio.openStream()` permits writing all input before reading events. Its default queue remains unbounded to avoid blocking a writer waiting for `finish()`. Drain live events concurrently. For complete audio buffers use `provider.audio.transcribeStream()` to get a bounded iterator. Shared operations keep replay history until released.

Provider and chat hooks in Node run before operation hooks. Each registration returns an unsubscribe function. Rust captures client hooks when the operation is created. Keep the returned guard alive while creating operations that should receive the hook. Use `async_client.sync_client()` for the same client-wide registration. Event listeners observe chat sends, including immediate sends. Lifecycle hooks apply to lazy operations.

```js
async function preparedReply(provider) {
  const off = provider.addHook({
    before(message, ctx) { ctx.prompt = message.text.trim(); }
  });
  const logPart = event => console.log(event.partId);
  provider.on("output.delta", logPart);
  try {
    return await provider.chats.ask(" Summary ").wait();
  } finally {
    provider.off("output.delta", logPart);
    off();
  }
}
```

```rust
use webaiprovider::{Client, OperationContext, OperationHook, Result};

struct Prepare;
impl OperationHook for Prepare {
    fn before_send(&self, ctx: &mut OperationContext) -> Result<()> {
        ctx.prompt = ctx.prompt.trim().to_owned();
        Ok(())
    }
}

fn prepared_reply(client: &Client) -> Result<()> {
    let _hook = client.add_hook(Prepare);
    let _events = client.on_event(|ev| println!("{:?}", ev.kind));
    let op = client.chats().ask(" Summary ")?;
    println!("{}", op.wait()?.text);
    Ok(())
}
```

| Capability | Coverage |
| --- | --- |
| Mutable request | Both SDKs use the final prompt, model and effort. Custom metadata stays local. The context exposes no account data. Rust keeps the prepared request in `op.context()`. |
| History and projects | Both read active conversation branches, flat messages, nested turn arrays with analysis and final channels, row-based pages and file metadata. `project.resources` and `ProjectInfo::resources()` merge docs and files by ID. Node `project.refresh()` reloads the snapshot. Use the raw result for unrecognized formats. |
| Citations and files | Both support nested citations, file IDs and simple inline Markdown links. HTTP(S) links become sources and `sandbox:/mnt/data/` references become artifacts. The normalized views limit each result to 128 items and bound metadata traversal. Raw events remain available. Treat links as untrusted references. No automatic retrieval occurs. |
| Resource events | Both SDKs publish successful `chat.prepared`, `chat.updated`, `chat.deleted`, `chat.branched`, `chat.moved`, `project.created`, `project.updated`, `project.deleted`, `project.attachment.added` and `project.attachment.removed` events. Chat sends also publish `chat.send.started` and a terminal event. |
| Generic file references | `response.fileReferences` and `response.file_references()` inspect nested event metadata for HTTP(S) targets, owner IDs, names, media types and byte counts. They deduplicate URLs and stop at depth 7, 2,048 visited nodes or 128 files. Provider-specific target resolvers and full Markdown parsing are outside this view. |

### Scoped subscriptions and duplex audio

Node returns an unsubscribe function. Rust returns a guard. Keep it alive for as long as you need the subscription. Both support custom predicates and `publish` for application events. A resource ID scopes a chat or project, and the related ID identifies the branch, destination project or file. Use short synchronous predicates. Node invokes listeners in order without awaiting their promises and accepts `onError` in the filter. Rust isolates listener panics, takes a stream subscriber snapshot at dispatch and invokes the listeners on the sender thread. Avoid blocking that thread. These envelopes cover SDK actions with known identifiers. They cannot observe remote changes made by other clients.

Node preparation hooks can return `{ ...ctx, prompt: "new" }` or an equivalent promise. Rust hooks may assign `*ctx = OperationContext { prompt: "new".into(), ..Default::default() }`. Later hooks see the replacement. The chat binding and cancellation token stay attached to the original operation.

The default duplex mode retains events for iteration after `finish()`. To consume immediately, select `delivery: "callback"` with a synchronous handler. Each event crosses the existing 64-slot native queue, then the SDK releases it. This mode has no JS replay queue or extra reader thread. Iteration fails explicitly. Await writes in order. `finish()` drains accepted events. A throwing or promise-returning handler cancels the child token and surfaces the error on a write or finish. Explicit cancellation may deliver the accepted prefix. Payload size and any data kept by the handler remain the application's responsibility.

```js
async function transcribe(provider, chunks, consumeNow) {
  const stream = await provider.audio.openStream({}, {
    delivery: "callback",
    onEvent(event) { consumeNow(event.text); }
  });
  try {
    for await (const chunk of chunks) await stream.push(chunk);
    return await stream.finish();
  } finally {
    await stream[Symbol.asyncDispose]();
  }
}

function watchProject(provider, projectId) {
  return provider.events.subscribe({
    resourceId: projectId,
    predicate: ev => ev.name.startsWith("project.")
  }, ev => console.log(ev.name, ev.relatedId));
}
```

```rust
use webaiprovider::{Client, Subscription};

fn watch_project(client: &Client, id: String) -> Subscription {
    client.events().subscribe(
        move |ev| ev.resource_id == id && ev.name.starts_with("project."),
        |ev| println!("{} {:?}", ev.name, ev.related_id)
    )
}
```

## Python Collection & Rich Message Models

- **Common Python Query Surface:** `list(predicate=None, *, limit=50, **options)` *(local `Collection` / `ModelsCollection` default `limit=None`)*, `get(item_id)`, `first(...)`, `last(...)`, `single(...)`, `find(query, *, exact=False, startswith=False, endswith=False, single=False, last=False, **options)`, `search(...)`
- **`Attachment` & `Attachments`:** `Attachment.from_path(...)`, `from_bytes(...)`, `from_text(...)`, `read_bytes()` · `Attachments`: `create`, `update`, `delete`, `total_size`
- **`Message` / `AsyncMessage`:** `text`, `response`, `sources`, `artifacts`, `edit(new_content, *, model=None)`
- **`Response`:** `id`, `remote_id`, `text`, `parts -> ResponseParts` (`ThinkingPart`, `ToolPart`, `TextPart`), `message`, `model`, `sources` (`Source`), `artifacts` (`Artifact`: `read_bytes()`, `read_text()`, `save()`), `research`, `timing` (`TimingMetrics`), `metadata`, `chat`, `retry()`, `branch()`, `start_research()`, `pause_research()`, `cancel_research()`, `wait_research()`
- **`ResponsesCollection` / `AsyncResponsesCollection`:** `create`, `edit`, `update`, `retry`, `list(predicate=None, *, limit=50, fresh=False)`, `delete` *(local drafts only)*

[Back to top](#contents)

---

## Models & Projects

- **C (`C99 ABI`):** `wp_models_list`, `wp_projects_{list_page,list_chats,options,get,create,update,delete}`, `wp_projects_attachments_{list,upload,delete}`
- **Python (`webai-provider`):**
  - `Models` (`AUTO`, `LOW`, `MEDIUM`, `HIGH`), `ModelsCollection` (`ttl = 300.0`, `list`, `get`, `find`, `search`, `resolve`, `refresh`), `ModelRef` (`default_effort_id`, `select()`), `EffortRef`, `ModelSelection`
  - Static catalogs: `ChatGPTModels`, `ClaudeModels`, `GeminiModels`, `GrokModels`
  - `ProjectsCollection`: `create(title, *, instruction=None)`, `update`, `delete`, `options()` · `Project` (`instruction`: `get`, `edit`, `clear`; `chats`; `attachments`: `create`, `create_many`, `delete`, `delete_many`, `download`, `update`)
- **Rust (`webai-provider`):**
  - Sync & Async: `models().{list,catalog,find}`, `projects().{list_page,list_projects,list_chats,options,get,create,update,delete,list_attachments,upload_attachment,delete_attachment}`, `ModelCatalog`, `ProjectInfo`, `ProjectOptions`, `AttachmentInfo`
- **Node.js (`webai-provider`):**
  - `provider.models.{catalog,list,find}`, `provider.projects.{list,listChats,options,get,create,update,delete,listAttachments,uploadAttachment,deleteAttachment}` (`Project`, `ModelCatalog`)

[Back to top](#contents)

---

## Tools & Deep Research

- **C (`C99 ABI`):** `wp_tool_kind_t` (`WP_TOOL_NONE`, `WP_TOOL_WEB_SEARCH`, `WP_TOOL_IMAGE_GENERATION`, `WP_TOOL_DEEP_RESEARCH`), `wp_research_status_t` (`WP_RESEARCH_PLANNING`..`WP_RESEARCH_FAILED`), `wp_research_{start,approve,poll,cancel}`
- **Python (`webai-provider`):**
  - Tools: `Tool`, `WebSearchTool()`, `ImageGenerationTool()`, `DeepResearchTool(auto_start=False)`, `GeminiDeepResearchTool(auto_start=False, sources=DeepResearchSources.WEB)` (`webaiprovider.providers.gemini`: `DeepResearchSources.WEB | CHAT | WEB_AND_CHAT`)
  - Research state: `ResearchStatus`, `ResearchPlan`, `ResearchState`, plus `ResearchPlanReady` / `ResearchProgressEvent` stream events & `Response.{start,pause,cancel,wait}_research()`
- **Rust (`webai-provider`):** `ToolKind`, `ResearchStatus`, `ResearchSession`, `client.research().{start,approve,poll,cancel}` · `async_client.research().{start,approve,poll,cancel}`
- **Node.js (`webai-provider`):** `ToolKind`, `ResearchStatus`, `provider.research.{start,approve,poll,cancel}`

[Back to top](#contents)

---

## Audio & Speech-to-Text

- **C (`C99 ABI`):** `wp_audio_format_t`, `wp_transcription_event_kind_t`, `wp_audio_config_t`, `wp_transcription_event_t`, `wp_audio_{limits,open_stream,stream_push,stream_finish,stream_cancel,stream_destroy,transcribe,transcribe_stream}`
- **Python (`webai-provider`):**
  - `provider.audio` (`Audio` / `AsyncAudio`): `limits`, `inspect()`, `validate()`, `transcribe()`, `transcribe_stream()`, `session()`
  - Types: `AudioFormat`, `AudioSource`, `AudioLimits`, `AudioInfo`, `TranscriptionEvent`, `TranscriptionEventType`, `TranscriptionResult`, `TranscriptionSession`, `AsyncTranscriptionSession`
- **Rust (`webai-provider`):** `AudioFormat`, `AudioConfig`, `AudioLimits`, `TranscriptionEventKind`, `TranscriptionEvent`, `TranscriptionResult`, `AudioStream`, `AsyncAudioStream`, `audio().{limits,limits_info,open_stream,transcribe,transcribe_stream}`
- **Node.js (`webai-provider`):** `AudioFormat`, `TranscriptionEventKind`, `AudioStream`, `provider.audio.{limits,openStream,transcribe,transcribeStream}`

[Back to top](#contents)

---

## Transport, WebSockets, Frame Decoders, LZ4 & Sentinel

### 1. C (`include/webaiprovider/transport.h` & `webaiprovider.h`)

- **Transport & VTable:** `wp_transport_config_t`, `wp_http_request_t`, `wp_http_response_t`, `wp_http_head_t`, `wp_transport_vtable_t`, `wp_transport_create`, `wp_transport_origin`, `wp_transport_send`, `wp_transport_stream`, `wp_transport_record_rate_limit`, `wp_transport_destroy`
- **WebSockets:** `wp_ws_frame_flags_t`, `wp_ws_connect`, `wp_ws_send`, `wp_ws_recv`, `wp_ws_close`, `wp_ws_destroy`
- **Frame Decoders:** `wp_sse_config_t`, `wp_sse_frame_t`, `wp_sse_decoder_create`, `wp_sse_decoder_feed`, `wp_sse_decoder_destroy`, `wp_jspb_config_t`, `wp_jspb_decoder_create`, `wp_jspb_decoder_feed`, `wp_jspb_decoder_destroy`
- **Compression, Timing & Sentinel:** `wp_lz4_compress`, `wp_lz4_decompress`, `wp_retry_after_parse`, `wp_sentinel_runtime_{create,destroy,prepare_turn,build_requirement_token,solve_challenge,clear}`, `wp_sentinel_fnv1a_utf8`, `wp_sentinel_solve_pow`, `wp_sentinel_pow_result_free`

### 2. Python (`webaiprovider.transport` & `_core`)

- **HTTP & Sentinel:** `TransportConfig`, `HTTPTransport`, `AsyncHTTPTransport`, `HttpSession`, `AsyncHttpSession`, `Transport`, `AsyncTransport`, `TransportResponse`, `StreamResponse`, `AsyncStreamResponse`, `DownloadSource`, `parse_retry_after`, `_core.SentinelRuntime`
- **Frames:** `SSEFrameDecoder`, `SSEFrame`, `JSPBFrameDecoder`

### 3. Rust (`webai-provider`)

- `SseDecoder` (`new`, `with_limits`, `feed`; implements `Send`), `SseFrame`
- `JspbDecoder` (`new`, `feed`; implements `Send`)
- `SentinelRuntime` (`new`, `build_requirement_token`, `solve_challenge`, `clear`)
- `lz4_compress`, `lz4_decompress`, `parse_retry_after_ms`, `sentinel_fnv1a_utf8`

### 4. Node.js (`webai-provider`)

- `SseDecoder`, `JspbDecoder`, `SentinelRuntime` (`buildRequirementToken`, `solveChallenge`, `clear`)
- `lz4Compress`, `lz4Decompress`, `parseRetryAfterMs`, `sentinelFnv1aUtf8`

[Back to top](#contents)

---

## Errors & Status Codes

- **C (`include/webaiprovider/errors.h`):** `wp_status_t` (`WP_OK = 0`; core `1..9`; network/stream `100..105`; auth/quota `200..205`; content/audio `300..302`; browser profile `400..409`), `wp_tristate_t`, `wp_error_t`, `wp_error_init()`, `wp_error_reset()`, `wp_status_code_name()`
- **Python (`webaiprovider.errors` & provider error modules):**
  - Core & shared: `WebAIProviderError`, `RequestNotSentError`, `StreamError`, `FrameDecodeError`, `AuthenticationError`, `AccountPaused`, `FeatureUnavailable`, `RateLimited`, `ChatRateLimit`, `PromptTooLong`, `CompatibilityError`, `RemoteNotFound`, `AmbiguousMatchError`, `UnsupportedOperationError`, `OperationCancelledError`, `ConfigurationError`, `ContentError`, `AudioValidationError`, `TranscriptionError`
  - Profile: `ProfileError` + `ProfileNotFoundError`, `ProfileSessionNotFoundError`, `ProfileDependencyError`, `ProfilePermissionError`, `ProfileDatabaseError`, `ProfileKeyringError`, `ProfileDecryptionError`, `ProfileTimeoutError`, `ProfileInvalidResultError`
  - Provider extensions: `ChatGPTError`, `ChatGPTAuthenticationError`, `SentinelCompatibilityError` · `ClaudeError`, `ClaudeCompatibilityError`, `ClaudeRequestNotSent`, `ClaudeStreamError` · `GeminiError`, `GeminiSignInRequired`, `GeminiGenerationRejected`, `GeminiNotFoundError`, `GeminiCompatibilityError`, `GeminiStreamError`
- **Rust (`webaiprovider::error`):** `WebAIError { status, kind: ErrorKind, code, provider, http_status, retry_after_ms, message_submitted, capability, fatal, message }` *(plus `.retry_after() -> Option<Duration>`)* with `ErrorKind` matching all 35 status variants + `Unknown(i32)`
- **Node.js (`webai-provider`):** `WebAIProviderError` and all 29 typed JS subclasses re-exported directly from `"webai-provider"` (including `RateLimited` with `.retryAfter`, `FeatureUnavailable` with `.capability`, and all `Profile*Error` classes)

[Back to top](#contents)

---

[← Previous: 07 · Audio and Speech-to-Text](audio-and-transcription.md) · [Documentation Map](README.md) · [Next: 09 · Native Core Architecture →](native-core.md)
