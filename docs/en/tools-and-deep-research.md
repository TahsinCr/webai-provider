[← Previous: 05 · Events, Transport, and Errors](events-transport-and-errors.md) · [Documentation Map](README.md) · [Next: 07 · Audio and Speech-to-Text →](audio-and-transcription.md)

# 06 · Tools and Deep Research

Pass explicit tool selection (`WebSearch`, `ImageGeneration`, `DeepResearch`) per turn across **C**, **Python**, **Rust**, and **Node.js**, cancel running Deep Research sessions across any binding, and use Python's full interactive `DeepResearchTool` / `GeminiDeepResearchTool` lifecycle (`start_research()`, `pause_research()`, `cancel_research()`, `wait_research()`) and `Artifact` helpers.

---

## Contents

- [Supported Tools by Provider](#supported-tools-by-provider)
- [Enabling Tools & Cancelling Research (`C` → `Python` → `Rust` → `Node.js`)](#enabling-tools--cancelling-research-c--python--rust--nodejs)
- [Python Web Search (`WebSearchTool`)](#python-web-search-websearchtool)
- [Python Image Generation & Artifacts (`ImageGenerationTool` & `Artifact`)](#python-image-generation--artifacts-imagegenerationtool--artifact)
- [Python Deep Research Lifecycle (`DeepResearchTool` & `GeminiDeepResearchTool`)](#python-deep-research-lifecycle-deepresearchtool--geminideepresearchtool)
  - [Plan Approval, Polling & Reports (`response.research`)](#plan-approval-polling--reports-responseresearch)
  - [Streaming Research Events (`ResearchPlanReady` & `ResearchProgressEvent`)](#streaming-research-events-researchplanready--researchprogressevent)

---

## Supported Tools by Provider

Providers validate requested tools against `wp_client_capabilities` / `provider.capabilities` before sending a request (returning `WP_ERR_FEATURE_UNAVAILABLE` / `FeatureUnavailable` when unsupported):

| Tool | Capability | ChatGPT | Gemini | Grok | Claude |
| --- | --- | :---: | :---: | :---: | :---: |
| `WP_TOOL_WEB_SEARCH` / `WebSearchTool()` | `WEB_SEARCH` | Yes | Yes | Yes | Yes |
| `WP_TOOL_IMAGE_GENERATION` / `ImageGenerationTool()` | `IMAGE_GENERATION` | Yes | Yes | Yes | No |
| `WP_TOOL_DEEP_RESEARCH` / `DeepResearchTool(...)` | `DEEP_RESEARCH` | Yes | Yes | No | No |
| `GeminiDeepResearchTool(auto_start=False, sources=...)` *(Python)* | `DEEP_RESEARCH` | No | Yes | No | No |

- On **Claude**, server-side web search (`web_search_v0`) is enabled automatically in completions, so requesting `WebSearch` succeeds cleanly.
- Passing a provider-specific tool like `GeminiDeepResearchTool` to another provider or through the generic `WebAIProvider` facade raises `UnsupportedOperationError`.
- In Python, `tool_timeout=` accepts a finite positive `int` or `float` (seconds) or `None`.

[Back to top](#contents)

---

## Enabling Tools & Cancelling Research (`C` → `Python` → `Rust` → `Node.js`)

In **C**, **Rust**, and **Node.js**, pass `wp_tool_kind_t` / `ToolKind` in send options; discovered citations arrive on `WP_EVENT_SOURCE_DISCOVERED` (`SourceDiscovered`), generated artifacts arrive on `WP_EVENT_ARTIFACT_DISCOVERED` (`ArtifactDiscovered`), and Deep Research events arrive on `WP_EVENT_RESEARCH_PLAN_READY` / `WP_EVENT_RESEARCH_PROGRESS`. You can cancel an active research session by ID via `research.cancel`:

### 1. C (`C99 ABI`)

```c
wp_chat_send_options_t opts;
wp_chat_send_options_init(&opts);
opts.prompt = WP_STR_LIT("Summarize the latest WASI 0.2 roadmap with citations.");
opts.tool = WP_TOOL_WEB_SEARCH; /* or WP_TOOL_IMAGE_GENERATION / WP_TOOL_DEEP_RESEARCH */
opts.temporary = 1;

wp_timing_snapshot_t timing = {.struct_size = sizeof(timing)};
wp_chats_send_stream(client, &opts, stream_cb, NULL, &timing, &err);

/* Cancel an inflight Deep Research session when needed: */
wp_research_cancel(client, WP_STR_LIT("<session_id>"), &err);
```

### 2. Python (`webai-provider`)

```python
response = await chat.ask(
    "Summarize the latest WASI 0.2 roadmap with citations.",
    tool=WebSearchTool(),
    tool_timeout=60.0,
)
# Or cancel an active research session:
await response.cancel_research()
```

### 3. Rust (`webai-provider`)

```rust
use webaiprovider::{AsyncChatSendOptions, ChatSendOptions, StreamEventKind, ToolKind};

let opts = ChatSendOptions {
    tool: ToolKind::WebSearch,
    temporary: true,
    ..Default::default()
};

client.chats().send_stream("Summarize WASI 0.2 with citations.", &opts, |ev| {
    if ev.kind == StreamEventKind::SourceDiscovered {
        println!("Source metadata: {}", ev.metadata_json);
    } else if ev.kind == StreamEventKind::OutputDelta {
        print!("{}", ev.text);
    }
    true
})?;
client.research().cancel("<session_id>")?;

// Async (`AsyncClient`) — `From<&ChatSendOptions>` preserves `tool`, `temporary`, and `cancel_token`:
// let mut stream = async_client.chats().stream("Summarize WASI 0.2.", &AsyncChatSendOptions::from(&opts));
// while let Some(ev) = stream.next().await { ... }
// async_client.research().cancel("<session_id>").await?;
```

### 4. Node.js (`webai-provider`)

```js
import { StreamEventKind, ToolKind } from "webai-provider";

for await (const ev of client.chats.stream("Summarize WASI 0.2 with citations.", {
  tool: ToolKind.WebSearch,
  temporary: true,
})) {
  if (ev.kind === StreamEventKind.SourceDiscovered) {
    console.log("Source:", ev.metadataJson);
  } else if (ev.kind === StreamEventKind.OutputDelta) {
    process.stdout.write(ev.text);
  }
}

// Cancel a Deep Research session by ID:
await client.research.cancel("<session_id>");
```

[Back to top](#contents)

---

## Python Web Search (`WebSearchTool`)

Use `WebSearchTool()` when you want structured `Source` objects (`title`, `url`, `snippet`, `kind`, `cited`, `metadata`) populated in `response.sources`:

```python
from webaiprovider import AsyncChatGPTWebAIProvider, WebAIAccount, WebAIProviderType, WebSearchTool

account = WebAIAccount.from_browser(WebAIProviderType.CHATGPT)

async with AsyncChatGPTWebAIProvider(account) as provider:
    chat = await provider.chats.create("Web Search", temporary=True)
    response = await chat.ask(
        "What is the official Python 3.13.0 release date?",
        tool=WebSearchTool(),
    )

    print(response.text)
    for source in response.sources:
        print(source.title, source.url, f"cited={source.cited}")
```

`Source.cited` is `True`, `False`, or `None` depending on whether the provider distinguishes directly cited sources from general search results.

[Back to top](#contents)

---

## Python Image Generation & Artifacts (`ImageGenerationTool` & `Artifact`)

Use `ImageGenerationTool()` to generate images and read or save the resulting `Artifact` objects in `response.artifacts`:

```python
from webaiprovider import GeminiWebAIProvider, ImageGenerationTool, WebAIAccount, WebAIProviderType

account = WebAIAccount.from_browser(WebAIProviderType.GEMINI)

with GeminiWebAIProvider(account) as provider:
    chat = provider.chats.create("Images", temporary=True)
    response = chat.ask(
        "Generate a minimal flat red circle on a plain white background.",
        tool=ImageGenerationTool(),
    )

    for artifact in response.artifacts:
        if artifact.mime_type.startswith("image/"):
            data = chat.download(artifact)
            # Or when the provider embeds inline bytes on the artifact:
            # data = artifact.read_bytes()
            # artifact.save("circle.png")
            print(artifact.name, artifact.mime_type, len(data))
```

- Image-only responses can leave `response.parts` empty while still populating `response.artifacts`.
- On **ChatGPT**, AI image generation is blocked inside `temporary=True` chats; use a regular chat and delete it afterward if disposable.
- Inline artifacts expose `artifact.read_bytes()`, `artifact.read_text(encoding="utf-8")`, and `artifact.save(path)`. Remote download URLs use `chat.download(artifact)` (SSRF-pinned, no redirects).
- On **Gemini**, generated images, inline Canvas documents (`immersive_entry_chip`), and code-execution artifacts (`contribution.usercontent.google.com`) also populate `response.artifacts`.

[Back to top](#contents)

---

## Python Deep Research Lifecycle (`DeepResearchTool` & `GeminiDeepResearchTool`)

### Plan Approval, Polling & Reports (`response.research`)

`DeepResearchTool(auto_start=False)` drives multi-step research workflows on ChatGPT and Gemini:

- **`auto_start=False`** *(default)*: Pauses after plan synthesis (`ResearchStatus.WAITING_FOR_APPROVAL`) so you can inspect `response.research.plan` before calling `response.start_research()`.
- **`auto_start=True`**: Approves and begins execution immediately when supported.

On Gemini, use `GeminiDeepResearchTool` from `webaiprovider.providers.gemini` to select research sources:

- `DeepResearchSources.WEB` (`"web"` — default for `GeminiDeepResearchTool`)
- `DeepResearchSources.CHAT` (`"chat"`)
- `DeepResearchSources.WEB_AND_CHAT` (`"web_and_chat"` — default when passing generic `DeepResearchTool` to Gemini)

When present, `response.research` returns a `ResearchState` snapshot:
- `state.status: ResearchStatus` — `PLANNING`, `WAITING_FOR_APPROVAL`, `RUNNING`, `PAUSED`, `COMPLETED`, `CANCELLED`, or `FAILED`
- `state.plan: ResearchPlan | None` — `plan_id`, `title`, `steps: tuple[str, ...]`, `countdown_seconds`
- `state.session_id`, `state.conversation_id`, `state.message_id`, `state.metadata`

Control methods on `Response`:
- `response.start_research(*, timeout=None)` — approves a waiting plan and starts execution.
- `response.pause_research()` — pauses a running research session where supported.
- `response.cancel_research()` — cancels the research session.
- `response.wait_research(*, timeout=None)` — polls until terminal state (`COMPLETED`, `CANCELLED`, `FAILED`) and returns the updated `Response` (including `text`, `sources`, and Markdown report `Artifact`).

```python
from webaiprovider import (
    AsyncGeminiWebAIProvider,
    DeepResearchTool,
    ResearchStatus,
    WebAIAccount,
    WebAIProviderType,
)
from webaiprovider.providers.gemini import DeepResearchSources, GeminiDeepResearchTool

account = WebAIAccount.from_browser(WebAIProviderType.GEMINI)

async with AsyncGeminiWebAIProvider(account) as provider:
    chat = await provider.chats.create("Deep Research")
    response = await chat.ask(
        "Compare Python 3.13 free-threading trade-offs.",
        tool=GeminiDeepResearchTool(
            auto_start=False,
            sources=DeepResearchSources.WEB_AND_CHAT,
        ),
        tool_timeout=180.0,
    )

    if response.research and response.research.status == ResearchStatus.WAITING_FOR_APPROVAL:
        print("Plan:", response.research.plan)
        response = await response.start_research()

    final = await response.wait_research(timeout=300.0)
    print(final.text)
    for artifact in final.artifacts:
        if artifact.mime_type == "text/markdown":
            artifact.save("report.md")
```

### Streaming Research Events (`ResearchPlanReady` & `ResearchProgressEvent`)

When consuming `operation.stream()` for a Deep Research request, two specialized `StreamEvent` types are emitted:

- `OperationEvent.RESEARCH_PLAN_READY` → `ResearchPlanReady(plan: ResearchPlan, state: ResearchState)`
- `OperationEvent.RESEARCH_PROGRESS` → `ResearchProgressEvent(status: ResearchStatus, message: str, state: ResearchState | None)`

```python
from webaiprovider import DeepResearchTool, ResearchPlanReady, ResearchProgressEvent

op = chat.responses.create(
    "Summarize the state of Python packaging.",
    tool=DeepResearchTool(auto_start=True),
)

async for event in op.stream():
    if isinstance(event, ResearchPlanReady):
        print("Plan steps:", event.plan.steps)
    elif isinstance(event, ResearchProgressEvent):
        print(f"[{event.status.value}] {event.message}")

response = await op.wait()
```

### Multi-Language Research Lifecycle (`C` → `Rust` → `Node.js`)

The full Deep Research lifecycle (`start` → `approve` → `poll` → `cancel`) plus per-turn `tool_timeout_ms` runs in `libwebaiprovider` across all bindings:

- **C (`C99 ABI`):** `wp_research_start(client, prompt, chat_id, model_id, cancel_tok, &session_json, &err)`, `wp_research_approve(...)`, `wp_research_poll(...)`, `wp_research_cancel(...)`
- **Rust (`webai-provider`):**
  ```rust
  let session = async_client.research().start("Compare async engines", None, None, None).await?;
  let approved = async_client.research().approve(&session.session_id, Some(&session.chat_id), None).await?;
  let updated = async_client.research().poll(&approved.session_id, Some(&approved.chat_id), None).await?;
  ```
- **Node.js (`webai-provider`):**
  ```ts
  const session = await provider.research.start("Compare async engines");
  const approved = await provider.research.approve(session.sessionId, { chatId: session.chatId });
  const updated = await provider.research.poll(approved.sessionId, { chatId: approved.chatId });
  ```

[Back to top](#contents)

---

[← Previous: 05 · Events, Transport, and Errors](events-transport-and-errors.md) · **Next:** [07 · Audio and Speech-to-Text →](audio-and-transcription.md)
