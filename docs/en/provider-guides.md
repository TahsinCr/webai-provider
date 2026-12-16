[← Previous: 03 · Models and Projects](models-and-projects.md) · [Documentation Map](README.md) · [Next: 05 · Events, Transport, and Errors →](events-transport-and-errors.md)

# 04 · Provider-Specific Guides

All four bindings (**C**, **Python**, **Rust**, **Node.js**) share native C++20 protocol engines in `src/providers/` that normalize ChatGPT, Claude, Gemini, and Grok behind one contract, while each site's web protocol still imposes distinct cookie policies, file/size rules, branching/move capabilities, and provider-specific quirks.

---

## Contents

- [Summary Comparison](#summary-comparison)
- [ChatGPT](#chatgpt)
- [Claude](#claude)
- [Gemini](#gemini)
- [Grok](#grok)

---

## Summary Comparison

| Provider | Fixed Origin | Key Capabilities |
| --- | --- | --- |
| **ChatGPT** | `https://chatgpt.com` | `branch()`, `move_to(project \| None)` |
| **Claude** | `https://claude.ai` | `move_to(project)` *(no unassign)* |
| **Gemini** | `https://gemini.google.com` | `branch()`, Notebook `projects` |
| **Grok** | `https://grok.com` | `move_to(project)` *(no unassign)* |

#### Platform & Protocol Caveats

- **ChatGPT:** Supports `memory_share=False` (Python) and `move_to(None)`; runs native C99 Sentinel PoW/FNV-1a/XOR (`wp_sentinel_*`) and supports CDP cookie capture across `browser-auth`.
- **Claude:** No `branch()`; allows up to 20 files per chat (`30 MiB` max) with a strict extension allowlist; handles `4421` STT redial fallback automatically.
- **Gemini:** No `move_to()`; uses Notebook-backed `projects`; requires `OSID` + `__Secure-OSID` + `__Secure-1PSID`; refuses login redirects; strips the JSPB anti-XSSI prefix `)]}'\n\n`.
- **Grok:** No `branch()` and no `CAP_EFFORT`; uploads media via `assets.grok.com` under strict chat limits (`3 MiB` per file, `10 MiB` total); account quota exhaustion raises `RateLimited`.

In **C (`WP_PROVIDER_*`)**, **Rust (`ProviderType::*`)**, and **Node.js (`ProviderType.*`)**, `Client` switches engines automatically from the `Account`'s provider type. In **Python**, `WebAIProvider(account)` / `AsyncWebAIProvider(account)` likewise auto-dispatch, or you can import concrete classes (`ChatGPTWebAIProvider`, `AsyncGeminiWebAIProvider`, etc.) when you need IDE typing on provider-specific options such as `memory_share=False` or `GeminiDeepResearchTool`. For tool support matrices, see [06 · Tools and Deep Research](tools-and-deep-research.md).

[Back to top](#contents)

---

## ChatGPT

- **Origin & Auth (`C` / `Rust` / `Node` / `Python`):** Uses `https://chatgpt.com`, validating `__Secure-next-auth.session-token` (or `__Secure-authjs.session-token`), with optional `__Host-next-auth.csrf-token`, `oai-did`, `__cf_bm`, and `cf_clearance`. On `open()`, `/api/auth/session` resolves the bearer `accessToken`.
- **Native Sentinel (`C` → `Python` → `Rust` → `Node.js`):** Proof-of-work and FNV-1a token hashing (`wp_sentinel_fnv1a_utf8`, `wp_sentinel_solve_pow`) run directly in compiled C99 across every binding (replacing Python loops).
- **Streaming Wire Format:** SSE (`text/event-stream`). Both C++20 and Python handle incremental token deltas, reasoning/thinking blocks, tool calls, and citation discovery (`SourceDiscovered`).
- **Branching & Temporary Chats:** `chats.branch` (`wp_chats_branch`, `chat.branch()`, `client.chats().branch()`, `client.chats.branch()`) is supported. AI image generation is blocked inside `temporary=True` chats; use a regular chat and delete it after generation.
- **File Limits:** Up to **10 files per prompt**; **512 MiB** general limit, **20 MiB** images, **50 MiB** spreadsheets.
- **Python Concrete Class Highlights (`ChatGPTWebAIProvider` / `AsyncChatGPTWebAIProvider`):**
  - Extra constructor params: `session: BrowserSession | None = None` (`webaiprovider.providers.chatgpt.auth.BrowserSession(file, cdp_url=...)`), `client_factory=None`.
  - **Memory Isolation:** `projects.create(..., memory_share=False)` keeps memory scoped inside the project rather than global account memory (`True` default).
  - **Moving & Detaching Chats:** `chat.move_to(proj_a)`, `chat.move_to(proj_b)`, and `chat.move_to(None)` (detach to top-level list) are all supported.
  - **Typed Errors:** `ChatGPTError`, `ChatGPTAuthenticationError`, `SentinelCompatibilityError`.

[Back to top](#contents)

---

## Claude

- **Origin & Auth:** Uses `https://claude.ai` and requires `sessionKey` (plus `lastActiveOrg`, `anthropic-device-id`, `__cf_bm`, `cf_clearance`). Both native C++20 and Python engines inspect `/api/bootstrap` during `open()` to pick the active organization carrying `"chat"` capability and cache `(organization, catalog)`.
- **Streaming Wire Format:** SSE (`text/event-stream`), emitting both legacy (`web_search_tool_result`, `citations_delta`) and current (`tool_result` with `name="web_search"`, `citation_start_delta`) citation structures.
- **Branching & Moving Chats:** `branch()` is unsupported (`WP_ERR_FEATURE_UNAVAILABLE` / `FeatureUnavailable`). In Python, `chat.move_to(project)` moves an unassigned chat into a project; reassigning across projects or `move_to(None)` is unsupported.
- **Draft Title Persistence:** Titles passed at creation time are sent on the first completion turn so the conversation keeps its name even if the initial stream is interrupted.
- **File Limits:** Up to **20 files per chat**, **30 MiB max each**, restricted to allowlisted extensions: `.pdf`, `.docx`, `.csv`, `.txt`, `.html`, `.htm`, `.odt`, `.rtf`, `.epub`, `.json`, `.xlsx`, `.png`, `.jpg`, `.jpeg`, `.gif`, `.webp`.
- **Typed Python Errors:** `ClaudeError`, `ClaudeCompatibilityError`, `ClaudeRequestNotSent`, `ClaudeStreamError` (`webaiprovider.providers.claude.errors`).

[Back to top](#contents)

---

## Gemini

- **Origin & Auth:** Uses `https://gemini.google.com`. Alongside `__Secure-1PSID`, active web sessions require `OSID` and `__Secure-OSID` (and commonly `SID`, `SIDCC`, `__Secure-1PSIDTS`, `__Secure-1PSIDCC`, `SAPISID` for audio STT). Both native C++20 and Python transports refuse Google sign-in redirects (`WP_ERR_ACCOUNT_PAUSED` / `GeminiSignInRequired`). In Python, `RotateCookies` refreshes are written atomically back to `FileCredentialStore`.
- **Wire Format:** Gemini WebChannel / batchexecute JSPB streams prefixed with the anti-XSSI header **`")]}'\n\n"`** and UTF-16 code-unit length prefixes (`length_includes_separator = true`).
  - Across **C** (`wp_jspb_decoder_create`), **Rust** (`JspbDecoder::new`), **Node.js** (`new JspbDecoder(...)`), and **Python** (`JSPBFrameDecoder` backed by `_core`), frame decoding counts UTF-16 code units accurately including split surrogate pairs (`🚀`, CJK/emoji chunks).
- **Notebook-Backed Projects & Branching:** `projects` maps to Gemini Notebooks (`notebooks` constructor parameter in Python `GeminiWebAIProvider` / `AsyncGeminiWebAIProvider`). `chats.branch` (`branch()`) is supported; `chat.move_to(...)` is not supported.
- **Isolated Uploads:** Upload pools omit account cookies and discard server response cookies. Per-prompt limits: up to **10 files**, **100 MiB** general limit, **2 GiB** video.
- **Artifacts:** Native/Python parsers expose generated images, inline Canvas documents (`immersive_entry_chip`), and code-execution artifacts (`contribution.usercontent.google.com`).
- **Typed Python Errors:** `GeminiError`, `GeminiSignInRequired`, `GeminiGenerationRejected` *(carries numeric rejection `.code`)*, `GeminiNotFoundError`, `GeminiCompatibilityError`, `GeminiStreamError` (`webaiprovider.providers.gemini.errors`).

[Back to top](#contents)

---

## Grok

- **Origin & Auth:** Uses `https://grok.com` and validates `sso` (or `sso-rw`), alongside `__cf_bm` / `cf_clearance`.
- **Wire Format:** Newline-delimited JSON (**NDJSON**) streaming.
- **Models & Effort:** Model discovery is supported (`grok-3`, `fast`, etc.), while reasoning effort selection (`CAP_EFFORT` / `Capability.EFFORT`) is unavailable (`efforts` is empty).
- **Workspaces, Moving Chats & Branching:** `projects` maps to Grok Workspaces. In Python, `chat.move_to(project)` is supported (unassign/reassign unsupported). `chats.branch` is unavailable across all bindings.
- **Images & Artifacts:** URLs on `assets.grok.com`, `generatedImageUrls`, attachment metadata, and inline Markdown asset links surface in artifact events and `response.artifacts`.
- **File Limits:** Up to **10 chat attachments**, **3 MiB max per file**, and **10 MiB total** (Workspaces allow up to **20 MiB**). Strict extension allowlist: `.pdf`, `.txt`, `.md`, `.csv`, `.json`, `.doc`, `.docx`, `.ppt`, `.pptx`, `.xls`, `.xlsx`, `.xlsm`, `.odt`, `.ods`, `.odp`, `.rtf`.
- **Quotas & Errors:** Grok defines no provider-specific Python subclasses; rate/quota exhaustion maps cleanly to `WP_ERR_RATE_LIMITED` / `RateLimited` (carrying `retry_after` and `message_submitted`) and `AccountPaused`.

[Back to top](#contents)

---

[← Previous: 03 · Models and Projects](models-and-projects.md) · **Next:** [05 · Events, Transport, and Errors →](events-transport-and-errors.md)
