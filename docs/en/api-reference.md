[← Previous: 07 · Audio and Speech-to-Text](audio-and-transcription.md) · [Documentation Map](README.md) · [Next: 09 · Native Core Architecture →](native-core.md)

# 08 · Multi-Language API Reference (v3.1.0)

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

- **Versioning:** `WP_VERSION_STRING` (`"3.1.0"`), `WP_ABI_VERSION_MAJOR` / `MINOR` / `PATCH`, `wp_abi_version() -> uint32_t`, `wp_version_string() -> const char*`
- **Views & Owned Buffers:** `wp_str_view_t`, `wp_bytes_view_t`, `wp_owned_str_t`, `wp_owned_bytes_t`, `wp_kv_t`, `wp_kv_list_t`, `wp_owned_kv_list_t`, `wp_owned_str_free()`, `wp_owned_bytes_free()`
- **Allocator:** `wp_allocator_t` *(custom `alloc`, `realloc`, `free`, `userdata`)*
- **Runtime:** `wp_runtime_options_t`, `wp_runtime_options_init(&opts)`, `wp_runtime_create(&opts, &rt, &err)`, `wp_runtime_destroy(rt)`
- **Cancellation:** `wp_cancel_token_create(alloc, &tok, &err)`, `wp_cancel_token_create_child(parent, alloc, &child, &err)`, `wp_cancel_token_cancel(tok)`, `wp_cancel_token_is_cancelled(tok)`, `wp_cancel_token_destroy(tok)`
- **C++20 RAII (`include/webaiprovider/webaiprovider.hpp`):** `wp::Runtime`, `wp::CancelToken`, `wp::Account`, `wp::Client`, `wp::SseDecoder`, `wp::JspbDecoder`, `wp::Result<T>`, `wp::Error`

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

### 2. Python (`webai-provider` & `webai-provider-browser-auth`)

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
  - `BrowserClientExt` on `Client` & `AsyncClient` + `BrowserAsyncClientExt`: `from_browser`, `from_cdp`, `from_login`, `from_*_async` (alongside core `Account::{from_shared_cookies,from_store,from_file}`)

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

- **Sync (`Client` — `Send + Sync`):** `ClientOptions`, `Client::create(&rt, &account)`, `Client::create_with_options`, `open(&mut self)`, `close(&mut self)`, `into_async(self)`, `lifecycle_state()`, `provider()`, `capability_mask()`, `has_capability(Capability)`, sub-views `.chats()`, `.models()`, `.projects()`, `.audio()`, `.research()`
- **Async (`AsyncClient` — `Clone + Send + Sync + 'static`, runtime-agnostic):** `AsyncClient::create(&rt, &account)`, `AsyncClient::create_with_options`, `AsyncClient::from_client`, `open(&self).await`, `close(&self).await`, `sync_client()`, `into_sync(self)`, sub-views returning `'static` futures / `ChatStream`: `.chats()`, `.models()`, `.projects()`, `.audio()`, `.research()`

### 4. Node.js (`webai-provider`)

- `new Client(runtime, account, options?: { originOverride?, allowPrivateIps?, verifyTls?, connectTimeoutMs?, readTimeoutMs? })`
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

- **Sync:** `Client::from_cookies`, `verify_account()`, `ChatSendOptions<'a>` + `ChatSendBuilder` (`model`, `effort`, `tool`, `tool_timeout_ms`, `temporary`, `project_id`, `attachment`, `attachments`), `client.chats()` (`prepare`, `send`, `send_stream`, `edit`, `retry`, `list_page`, `list_chats`, `get`, `rename`, `delete`, `branch`, `move_to_project`, `download_resource`), `AttachmentInput`, `Response`, `ChatHandle`, `StreamEvent`, `StreamEventKind`, `OperationState`, `TimingSnapshot`
- **Async (runtime-agnostic):** `AsyncClient::from_cookies`, `verify_account().await`, `AsyncChatSendOptions` + `AsyncChatSendBuilder`, `async_client.chats()`:
  - `stream(prompt, &AsyncChatSendOptions) -> ChatStream` (`next().await`, `collect_text().await`, `finish().await`, `try_next()`, `cancel()`, `timing()`, auto-cancels on `Drop`)
  - `prepare`, `send_stream`, `edit`, `retry`, `list_page`, `list_chats`, `get`, `rename`, `delete`, `branch`, `move_to_project`, `download_resource`

### 4. Node.js (`webai-provider`)

- `WebAIProvider` (`EventEmitter` hooks: `open`, `send`, `event`, `error`, `close`; `Symbol.asyncDispose`; `verifyAccount()`):
  - `chats.{send, stream, edit, retry, chat, prepare, get, list, rename, delete, branch, moveToProject, download}`
  - Supports `ChatSendOptions`: `chatId`, `model`, `effort`, `tool`, `toolTimeoutMs`, `temporary`, `cancelToken`, `signal` (`AbortSignal`), `action`, `targetMessageId`, `projectId`, `attachments`
- Low-level `client.chats`: `sendStream`, `stream`, `listPage`, `prepare`, `get`, `rename`, `delete`, `branch`, `moveToProject`, `downloadResource`

[Back to top](#contents)

---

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
  - `provider.audio` (`AudioCollection` / `AsyncAudioCollection`): `limits`, `inspect()`, `validate()`, `transcribe()`, `transcribe_stream()`, `session()`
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
