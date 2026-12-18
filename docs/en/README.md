# WebAI Provider Multi-Language Documentation

**WebAI Provider** is a multi-language client suite for interacting with **ChatGPT**, **Claude**, **Gemini**, and **Grok** web sessions. At its foundation sits a shared **C++20 native core exposing a pure C99 ABI (`libwebaiprovider`)**, accompanied by thin, idiomatic SDKs with full feature parity in **Python** (`webai-provider`), **Rust** (`webai-provider`), and **Node.js** (`webai-provider`), plus optional desktop **browser-auth** add-ons (`libwebaiprovider_browser_auth`, `webaiprovider-browser-auth`, `webai-provider-browser-auth`) for local browser profile discovery, cookie/CDP extraction, and interactive login.

> **Disclaimer:** Provider websites, private web protocols, and account limits can change without notice. This project is independent and is not affiliated with OpenAI, Anthropic, Google, or xAI.

---

## Contents

- [Architecture at a Glance](#architecture-at-a-glance)
- [Where Should You Start?](#where-should-you-start)
- [Documentation Map](#documentation-map)
- [Surface Parity Across Languages (C, Python, Rust, Node.js)](#surface-parity-across-languages-c-python-rust-nodejs)
- [Provider Feature Matrix](#provider-feature-matrix)
- [Execution Models Across Languages](#execution-models-across-languages)

---

## Architecture at a Glance

```mermaid
flowchart TB
    subgraph Apps["1 · Language SDKs & Desktop Add-ons"]
        direction LR
        subgraph LangCore["Core Client Bindings"]
            direction TB
            C_SDK["C / C++20 (webaiprovider.h / .hpp)"]
            PY_SDK["Python 3.10+ (webai-provider thin facade over _core)"]
            RS_SDK["Rust (webai-provider Sync + AsyncWebAIProvider)"]
            JS_SDK["Node.js 18+ (webai-provider WebAIProvider N-API + TS)"]
        end
        subgraph AuthAddons["Optional Desktop Add-ons (WP_BUILD_ADDONS)"]
            direction TB
            C_AUTH["C: libwebaiprovider_browser_auth"]
            PY_AUTH["Python: webaiprovider-browser-auth"]
            RS_AUTH["Rust: webai-provider-browser-auth"]
            JS_AUTH["Node.js: @webai-provider/browser-auth"]
        end
    end

    subgraph ABI["2 · Portable C99 ABI Boundary"]
        direction LR
        CORE_ABI["Core C99 ABI: Runtime · CancelToken · Account · Client · Chats · Projects · Audio · Research · Sentinel"]
        AUTH_ABI["Browser-Auth C99 ABI (browser_auth.h): Profiles · SQLite Cookies · CDP · Interactive Login"]
    end

    subgraph Native["3 · Native C++20 & C99 Core (libwebaiprovider)"]
        direction LR
        CONC["Runtime, SingleFlight & CancelToken (CURLSH* Pool · 300s BoundedCache)"]
        TRANS["libcurl HTTP/2 & WebSocket (DNS-Pinned SSRF Guard · yyjson · LZ4)"]
        ENGINES["Providers, Sentinel VM, Audio & Research Engines (ChatGPT · Claude · Gemini JSPB · Grok)"]
    end

    subgraph External["4 · Providers & Local Browser Storage"]
        direction LR
        WEB["chatgpt.com · claude.ai · gemini.google.com · grok.com"]
        BROWSERS["Local Browser Profiles / OS Keyring / Chromium CDP"]
    end

    C_SDK & PY_SDK & RS_SDK & JS_SDK --> CORE_ABI
    C_AUTH & PY_AUTH & RS_AUTH & JS_AUTH --> AUTH_ABI

    CORE_ABI --> CONC & TRANS & ENGINES
    AUTH_ABI --> BROWSERS
    AUTH_ABI -. "CDP WebSocket reuses wp_ws_*" .-> TRANS

    CONC <--> TRANS
    TRANS <--> ENGINES
    ENGINES <--> WEB
```

> Mobile & server builds configured with `-DWP_BUILD_ADDONS=OFF` exclude `AuthAddons` and SQLite completely while keeping the full `libwebaiprovider` core intact.

See [09 · Native Core Architecture](native-core.md) for the physical directory layout, concurrency guarantees, and design rules.

[Back to top](#contents)

---

## Where Should You Start?

- **Setting up for the first time?** Follow [01 · Getting Started and Accounts](getting-started.md) to build/install in **C**, **Python**, **Rust**, or **Node.js**, extract browser cookies (via the optional `browser-auth` add-ons) or supply stored cookies, and run your first prompt.
- **Building a chat stream or UI?** Go to [02 · Chats, Responses, and Streaming](chats-and-streaming.md) to handle live token deltas, reasoning blocks, cooperative cancellation (`wp_cancel_token_t` / `CancelToken` / `operation.cancel()`), and conversation branching/history.
- **Inspecting available models or notebooks?** Read [03 · Models and Projects](models-and-projects.md) for dynamic model catalogs, caching, effort tiers, and project management.
- **Debugging provider quirks or auth rules?** Check [04 · Provider-Specific Guides](provider-guides.md) for ChatGPT, Claude, Gemini, and Grok differences.
- **Wiring custom transport, frame decoders, allocators, or error handling?** Read [05 · Events, Transport, and Errors](events-transport-and-errors.md).
- **Enabling web search, image generation, or Deep Research?** Continue to [06 · Tools and Deep Research](tools-and-deep-research.md).
- **Adding dictation or audio transcription?** See [07 · Audio and Speech-to-Text](audio-and-transcription.md).
- **Looking up exact C signatures, Python classes, Rust structs, or TypeScript types?** Jump to [08 · Quick API Reference](api-reference.md).
- **Inspecting repository layout, C99 ABI boundaries, or mobile isolation?** See [09 · Native Core Architecture](native-core.md).

[Back to top](#contents)

---

## Documentation Map

Throughout every chapter, shared workflows are presented side-by-side in consistent order (**C (`C99 ABI`), Python, Rust, Node.js**), followed by language-specific capabilities where applicable.

| Document | Scope |
| --- | --- |
| **[01 · Getting Started and Accounts](getting-started.md)** | Installation, `browser-auth`, `Account`, `Client`, and stores |
| **[02 · Chats, Responses, and Streaming](chats-and-streaming.md)** | Streaming, cancellation, CRUD, branching, and Python operations |
| **[03 · Models and Projects](models-and-projects.md)** | Model catalogs, refresh policy, projects CRUD, and attachments |
| **[04 · Provider Guides](provider-guides.md)** | Platform caveats for ChatGPT, Claude, Gemini, and Grok |
| **[05 · Events, Transport, and Errors](events-transport-and-errors.md)** | Error taxonomy, native HTTP/WS, decoders, `EventBus`, and timing |
| **[06 · Tools and Deep Research](tools-and-deep-research.md)** | Tool selection, Deep Research lifecycle, and artifacts |
| **[07 · Audio and Speech-to-Text](audio-and-transcription.md)** | `audio.limits`, WebSockets, and `provider.audio` transcription |
| **[08 · Quick API Reference](api-reference.md)** | Side-by-side API index across all four languages and add-ons |
| **[09 · Native Core Architecture](native-core.md)** | Repo layout, C99 ABI boundary, concurrency, and packaging |

#### Guide Breakdown

- **01 · Getting Started and Accounts:** Building/installing across C/CMake, Python, Rust, Node.js; `browser-auth` add-ons (`list_profiles`, `extract_cookies`, `cdp_extract_cookies`); `Account`, `Client`, and Python `CredentialStore` / `from_login()`.
- **02 · Chats, Responses, and Streaming:** Streaming with `wp_chats_send_stream` / `op.stream()` / `chats().send_stream` / `chats.stream()`, cooperative cancellation, CRUD + branching, plus Python `MessageOperation`, `ResponseParts`, `wait_for()`, `chat.hooks`, and `Attachment`.
- **03 · Models and Projects:** `models.list` + cache refresh and `projects.list_page` across all 4 languages, plus Python `ModelRef`, `Models` tiers, `Projects` CRUD, and `project.attachments`.
- **04 · Provider Guides:** Platform specifics across native engines and Python: ChatGPT (`memory_share`, `move_to(None)`, `Sentinel`, CDP), Claude (org bootstrap, extensions), Gemini (`OSID`, `RotateCookies`, `GeminiNotebooks`), and Grok (`assets.grok.com`, quotas).
- **05 · Events, Transport, and Errors:** Unified error taxonomy (`wp_status_t` -> `WebAIProviderError` -> `ErrorKind` -> JS subclasses), C native transport & WebSocket, SSE/JSPB decoders, LZ4, `Retry-After`, custom C allocators, Python `EventBus`, and `SendTiming`.
- **06 · Tools and Deep Research:** Tool selection (`WP_TOOL_*` / `ToolKind` / `Tool`) and `research.cancel` across all 4 languages, plus Python `DeepResearchTool`, interactive plan approval (`start_research()`, `wait_research()`), and `Artifact`.
- **07 · Audio and Speech-to-Text:** `audio.limits` across all 4 languages, low-level WebSockets in C, and Python's `provider.audio` (`transcribe()`, `transcribe_stream()`, `session()`, `inspect()`, `validate()`).
- **08 · Quick API Reference:** Side-by-side reference tables covering C99 (`webaiprovider.h`, `transport.h`, `browser_auth.h`), Python (`webai-provider`), Rust (`webai-provider`), and Node.js (`webai-provider` & `@webai-provider/browser-auth`).
- **09 · Native Core Architecture:** Physical repository layout, strict C99 ABI & mobile add-on isolation rules, native concurrency parity, language binding layers, and PyPI/crates.io/npm packaging targets.

[Back to top](#contents)

---

## Surface Parity Across Languages (C, Python, Rust, Node.js)

The **C99 ABI (`libwebaiprovider`)** defines the portable native baseline shared identically by C, C++20, Rust, Node.js, and the `webaiprovider._core` CPython acceleration bridge. On top of that foundation, all four SDKs provide unified, strictly typed **`WebAIProvider` / `AsyncWebAIProvider`** facades, concrete provider subclasses (`ChatGPTWebAIProvider`, `ClaudeWebAIProvider`, `GeminiWebAIProvider`, `GrokWebAIProvider`), static typed model catalogs (`ChatGPTModels`, `ClaudeModels`, `GeminiModels`, `GrokModels`, `Models`), unified `Audio` / `AsyncAudio`, and `EventBus`.

| Feature Area | C99 ABI | Python | Rust | Node.js |
| --- | --- | --- | --- | --- |
| **Lifecycle** | `wp_runtime_t` / `wp_client_t` | `WebAIProvider` | `WebAIProvider` / `AsyncWebAIProvider` | `WebAIProvider` |
| **Cookies & FP** | `wp_cookie_policy_*` | `fingerprint_for` | `cookie_policy_*` | `cookiePolicy*` |
| **Streaming & Cancel** | `wp_chats_send_stream` | `op.stream()` | `send()` + `ChatStream` | `chats.stream()` |
| **Chat CRUD & Branch** | `wp_chats_*` | `ChatsCollection` | `chats().*` | `chats.*` |
| **Model Catalog** | `wp_models_list` | `provider.models` | `models().*` | `models.*` |
| **Projects & Attach** | `wp_projects_*` | `ProjectsCollection` | `projects().*` | `projects.*` |
| **Tools & Research** | `wp_research_*` | `Tool` + `.research` | `research().*` | `research.*` |
| **Audio & STT** | `wp_audio_*` | `provider.audio` | `audio().*` | `audio.*` |
| **Sentinel & Codecs** | `wp_sentinel_runtime_*` | `_core.SentinelRuntime` | `SentinelRuntime` | `SentinelRuntime` |
| **HTTP / WebSocket** | `wp_transport_*` / `wp_ws_*` | `TransportConfig` | `ClientOptions` | `ProviderOptions` |
| **Browser Add-on** | `libwebaiprovider_browser_auth` | `from_browser()` / `from_login()` | `webaiprovider_browser_auth` | `@webai-provider/browser-auth` |

#### API Surface Details by Area

- **Lifecycle:**
  C99 (`wp_runtime_t`, `wp_account_t`, `wp_account_verify`, `wp_client_t`) · C++20 (`WebAIProvider` / `AsyncWebAIProvider`) · Python (`WebAIAccount`, `WebAIProvider` / `AsyncWebAIProvider`) · Rust (`Runtime`, `Account`, `WebAIProvider<P>` / `AsyncWebAIProvider<P>`, `verify_account`) · Node.js (`Runtime`, `Account`, `WebAIProvider<P>`, `verifyAccount`).
- **Cookies & Fingerprint:**
  C99 (`wp_cookie_policy_*`, `wp_account_session_fingerprint`) · Python (`WebAIAccount.fingerprint_for`) · Rust (`cookie_policy_*`, `account.session_fingerprint()`) · Node.js (`cookiePolicyInfo`, `cookiePolicyValidate`, `account.sessionFingerprint()`).
- **Streaming, Attachments & Cancellation:**
  C99 (`wp_chats_send_stream` with `attachments`, `project_id`, `tool_timeout_ms`; `wp_cancel_token_t`) · Python (`op.stream()`, `chat.ask()`, `files=`, `op.cancel()`) · Rust (`send()` builder with `attachment`, `project_id`, `tool_timeout_ms`; `ChatStream`, `CancelToken`) · Node.js (`chats.send()` / `stream()` with `attachments`, `projectId`, `toolTimeoutMs`; `CancelToken` / `AbortSignal`).
- **Chat Prepare / List / Get / Rename / Delete / Branch / Move:**
  C99 (`wp_chats_{prepare,list_page,get,rename,delete,branch,move_to_project,download_resource}`) · Python (full `ChatsCollection` + `chat.move_to()`) · Rust (`chats().{prepare,list_chats,get,rename,delete,branch,move_to_project,download_resource}`) · Node.js (`chats.{prepare,list,get,rename,delete,branch,moveToProject,download}`).
- **Model Catalog & Cache Refresh:**
  C99 (`wp_models_list(client, force_refresh, ...)`) · Python (`provider.models` + `Models` tiers) · Rust (`models().catalog()` / `list()` / `find()`) · Node.js (`models.{catalog,list,find}`).
- **Projects / Workspaces / Notebooks & Attachments:**
  C99 (`wp_projects_{list_page,list_chats,options,get,create,update,delete}`, `wp_projects_attachments_*`) · Python (full `ProjectsCollection`: `list`, `create`, `update`, `delete`, `attachments`, `chats`) · Rust (`projects().{list_projects,list_chats,options,get,create,update,delete,list/upload/delete_attachment}`) · Node.js (`projects.{list,listChats,options,get,create,update,delete,listAttachments,uploadAttachment,deleteAttachment}`).
- **Tools (`WebSearch`, `ImageGen`, `DeepResearch`):**
  C99 (`wp_tool_kind_t` + `wp_research_{start,approve,poll,cancel}`) · Python (typed `Tool` classes + `response.research`) · Rust (`ToolKind` + `research().{start,approve,poll,cancel}`) · Node.js (`ToolKind` + `research.{start,approve,poll,cancel}`).
- **Audio & Speech-to-Text:**
  C99 (`wp_audio_{limits,open_stream,stream_push,stream_finish,stream_cancel,transcribe,transcribe_stream}`) · Python (`provider.audio`: `transcribe`, `transcribe_stream`, `session`, `limits`) · Rust (`audio().{limits_info,open_stream,transcribe,transcribe_stream}` + `AudioStream`) · Node.js (`audio.{limits,openStream,transcribe,transcribeStream}` + `AudioStream`).
- **Sentinel VM & SSE / JSPB / LZ4 Primitives:**
  C99 (`wp_sentinel_runtime_*`, `wp_sse_decoder_*`, `wp_jspb_decoder_*`, `wp_lz4_*`, `wp_retry_after_parse`) · Python (`_core.SentinelRuntime`, `SSEFrameDecoder`, `JSPBFrameDecoder`, `parse_retry_after`) · Rust (`SentinelRuntime`, `SseDecoder`, `JspbDecoder`, `lz4_*`, `parse_retry_after_ms`) · Node.js (`SentinelRuntime`, `SseDecoder`, `JspbDecoder`, `lz4Compress`/`Decompress`, `parseRetryAfterMs`).
- **Low-Level HTTP / WebSocket Transport:**
  C99 (`wp_transport_*`, `wp_ws_*`, `wp_transport_vtable_t`, `wp_allocator_t`) · Python (`TransportConfig` + native `libcurl` engine) · Rust (`ClientOptions`: `origin`, `proxy`, timeouts, TLS) · Node.js (`ClientOptions` / `ProviderOptions`: `origin`, `proxy`, timeouts, TLS).
- **Browser Cookie Add-on (`WP_BUILD_ADDONS`):**
  C99 (`libwebaiprovider_browser_auth`: `list_profiles`, `extract_cookies*`, `cdp_extract_cookies`, `login_interactive`) · Python (`webaiprovider-browser-auth` + `WebAIAccount.from_browser()` / `from_login()`) · Rust (`webai-provider-browser-auth`: `list_profiles`, `extract_cookies*`, `cdp_extract_cookies*`, `login_interactive*`) · Node.js (`@webai-provider/browser-auth`: `listProfiles`, `extractCookies*`, `cdpExtractCookies`, `loginInteractive`).

[Back to top](#contents)

---

## Provider Feature Matrix

At runtime, inspect `wp_client_capabilities` / `wp_client_has_capability` in C, `provider.capabilities` in Python, `client.has_capability` in Rust, or `client.hasCapability` in Node.js. All four language SDKs share identical native provider implementations:

| Feature | ChatGPT | Claude | Gemini | Grok |
| --- | :---: | :---: | :---: | :---: |
| Chat, history, rename, delete, temporary chat | Yes | Yes | Yes | Yes |
| Model discovery (`CAP_MODELS`) | Yes | Yes | Yes | Yes |
| Reasoning effort selection (`CAP_EFFORT`) | Yes | Yes | Yes | No |
| Edit & retry turns (`MESSAGE_EDIT` / `MESSAGE_RETRY`) | Yes | Yes | Yes | Yes |
| Chat branching (`CHAT_BRANCH`) | Yes | No | Yes | No |
| Projects, options & project attachments | Yes | Yes | Yes *(Notebook)* | Yes *(Workspace)* |
| Move chat into project | Yes | Yes | No | Yes |
| Detach chat from project | Yes | No | No | No |
| Web search (`WEB_SEARCH`) | Yes | Yes | Yes | Yes |
| Image generation (`IMAGE_GENERATION`) | Yes | No | Yes | Yes |
| Deep Research (`DEEP_RESEARCH`) | Yes | No | Yes | No |
| Speech-to-text (`TRANSCRIBE`) | Yes *(300 s)* | Yes *(600 s)* | Yes *(210 s)* | Yes |
| Prompt / chat file limits | 10 · 512 MiB | 20 · 30 MiB | 10 · 100 MiB | 10 · 3 MiB |

#### Matrix Notes & Attachment Limits

- **Projects (`Notebook` / `Workspace`):** On Gemini, `projects` maps to Notebooks; on Grok, `projects` maps to Workspaces.
- **Speech-to-Text (`TRANSCRIBE`):** ChatGPT caps at `300 s / 4 MiB`; Claude caps at `600 s`; Gemini caps at `210 s` with automatic 16 kHz resampling; Grok enforces no client-side duration cap.
- **Prompt / Chat File Limits:**
  - ChatGPT: up to 10 files, `512 MiB` max (`20 MiB` images, `50 MiB` spreadsheets).
  - Claude: up to 20 files per chat, `30 MiB` max with strict extension allowlist.
  - Gemini: up to 10 files, `100 MiB` max (`2 GiB` video).
  - Grok: up to 10 files, `3 MiB` per file (`10 MiB` total, docs/code formats only).

[Back to top](#contents)

---

## Execution Models Across Languages

Pick the binding and concurrency style that fits your host application:

- **C99 (`libwebaiprovider`) & C++20 (`webaiprovider.hpp`):**
  Calls such as `wp_chats_send_stream()` drive non-blocking `libcurl` (`curl_multi_poll` + `curl_multi_wakeup`) on the caller thread and invoke your stream callback synchronously as frames decode. Live audio (`wp_audio_open_stream`) runs an internal non-blocking worker and delivers `wp_transcription_event_t` callbacks cleanly.
- **Python (`webai-provider`):**
  - *Thin Native Facade:* Both blocking (`WebAIProvider`, `ChatGPTWebAIProvider`, ...) and `asyncio` (`AsyncWebAIProvider`, `AsyncChatGPTWebAIProvider`, ...) interfaces delegate all protocol execution, Sentinel PoW/VM, speech-to-text engines, HTTP/WebSocket transport, and decryption directly to the compiled `webaiprovider._core` and `webaiprovider_browser_auth._native` C extensions while preserving Python's full object model, typed exceptions, and `flowevent`-backed `EventBus` / `AsyncEventBus`.
- **Rust (`webai-provider`):**
  Provides **both synchronous (`WebAIProvider<P>`, `Audio`) and runtime-agnostic A2 asynchronous (`AsyncWebAIProvider<P>`, `AsyncAudio`, `AsyncMessageOperation`)** thread-safe (`Send + Sync`) APIs with zero external crates (`std::future::Future` + `std::task::Waker` + `Drop` cancellation via `CancelToken`), sealed capability traits (`SupportsBranch`, `SupportsMoveToProject`, `SupportsMemoryShare`, `SupportsProjects`, `SupportsWebSearch`, `SupportsImageGen`, `SupportsDeepResearch`, `SupportsAudio`), static typed model catalogs, standalone `EventBus`, and `Result<T, WebAIError>`. Async I/O runs on the shared C A2 reactor (`Reactor::shared()`) and `.await` works identically across `tokio`, `smol`, `async-std`, `futures`, `tauri`, and custom GUI event loops.
- **Node.js (`webai-provider`):**
  Exposes unified generic `WebAIProvider<P>` and concrete subclasses (`ChatGPTWebAIProvider`, `ClaudeWebAIProvider`, `GeminiWebAIProvider`, `GrokWebAIProvider`) with static typed model catalogs (`ChatGPTModels`, `ClaudeModels`, `GeminiModels`, `GrokModels`, `Models`), standalone `EventBus` (`ErrorPolicy`), `AbortSignal`, `[Symbol.asyncDispose]`, `Audio` (with C99 `inspect()`), `SentinelRuntime`, C99-backed `MemoryCredentialStore` / `FileCredentialStore` (`0o600` + `O_NOFOLLOW`), and full TypeScript definitions. All async HTTP/SSE/WebSocket I/O runs directly on Node's own **libuv event loop** via the native **A2 external reactor** (`uv_poll_init_socket` + `uv_timer_t` + unref'd `uv_async_t`) with **zero extra OS threads per request**.

[Back to top](#contents)

---

**Next:** [01 · Getting Started and Accounts →](getting-started.md)
