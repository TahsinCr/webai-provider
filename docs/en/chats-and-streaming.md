[← Previous: 01 · Getting Started and Accounts](getting-started.md) · [Documentation Map](README.md) · [Next: 03 · Models and Projects →](models-and-projects.md)

# 02 · Chats, Responses, Live Streaming, and Cancellation

This guide covers live token streaming (`ThinkingDelta` / `OutputDelta` / `SourceDiscovered` / `ArtifactDiscovered` / `GenerationEnd`), cooperative cancellation, and conversation management (`list`, `get`, `rename`, `delete`, `branch`) across **C**, **Python**, **Rust**, and **Node.js**, along with Python's high-level `Chat`, `MessageOperation`, `ResponseParts`, `wait_for()`, `chat.hooks`, and `Attachment` APIs.

---

## Contents

- [Live Streaming Responses (`C` → `Python` → `Rust` → `Node.js`)](#live-streaming-responses-c--python--rust--nodejs)
  - [Canonical Stream Events & Operation States](#canonical-stream-events--operation-states)
  - [Timing Metrics (`wp_timing_snapshot_t` / `TimingSnapshot`)](#timing-metrics-wp_timing_snapshot_t--timingsnapshot)
- [Cooperative Cancellation & Early Abort](#cooperative-cancellation--early-abort)
- [Chat Management & Branching (`C` → `Python` → `Rust` → `Node.js`)](#chat-management--branching-c--python--rust--nodejs)
- [Python High-Level Chat & Operation Guide](#python-high-level-chat--operation-guide)
  - [Collection Queries (`list`, `find`, `search`, `first`, `last`, `single`) & `get_with_responses`](#collection-queries-list-find-search-first-last-single--get_with_responses)
  - [`chat.ask()`, `prepare()`, `move_to()`, `download()`, `Attachment` & `Message`](#chatask-prepare-move_to-download-attachment--message)
  - [`response.parts`, `sources`, `artifacts`, Edit & Retry (`chat.responses`)](#responseparts-sources-artifacts-edit--retry-chatresponses)
  - [`wait_for()`, Stream Pausing, `op.cancel()`, and `chat.hooks`](#wait_for-stream-pausing-opcancel-and-chathooks)

---

## Live Streaming Responses (`C` → `Python` → `Rust` → `Node.js`)

Every binding drives provider responses incrementally without buffering entire replies in memory first. You can start a new chat (`chat_id` omitted / `""`) or continue an existing conversation (`chat_id = "..."`), request temporary/incognito mode (`temporary = 1` / `true`), pick a `model` / `effort`, and optionally select a `ToolKind`.

### 1. C (`C99 ABI`)

```c
#include <stdio.h>
#include "webaiprovider/webaiprovider.h"

static int stream_cb(const wp_stream_event_t *ev, void *userdata) {
    (void)userdata;
    switch (ev->kind) {
        case WP_EVENT_THINKING_DELTA:
            printf("[Thinking] %.*s", (int)ev->text.len, ev->text.data);
            break;
        case WP_EVENT_OUTPUT_DELTA:
            fwrite(ev->text.data, 1, ev->text.len, stdout);
            break;
        case WP_EVENT_SOURCE_DISCOVERED:
        case WP_EVENT_ARTIFACT_DISCOVERED:
            printf("\n[Metadata %d] %.*s\n", (int)ev->kind,
                   (int)ev->metadata_json.len, ev->metadata_json.data);
            break;
        case WP_EVENT_GENERATION_END:
            printf("\n--- Generation finished ---\n");
            break;
        default:
            break;
    }
    fflush(stdout);
    return 0; /* return non-zero to abort stream early */
}

void send_chat_message(wp_client_t *client, wp_cancel_token_t *cancel) {
    wp_chat_send_options_t opts;
    wp_chat_send_options_init(&opts);
    opts.prompt = WP_STR_LIT("Explain zero-copy frame parsing in three points.");
    opts.chat_id = WP_STR_LIT("");         /* empty = start new chat */
    opts.temporary = 1;                    /* incognito / temporary turn */
    opts.tool = WP_TOOL_NONE;
    opts.cancel_token = cancel;            /* optional cooperative cancel */

    wp_timing_snapshot_t timing = {.struct_size = sizeof(timing)};
    wp_error_t err;
    wp_error_init(&err);

    wp_status_t rc = wp_chats_send_stream(client, &opts, stream_cb, NULL, &timing, &err);
    if (rc != WP_OK) {
        fprintf(stderr, "Stream failed (%s): %.*s\n", err.code,
                (int)err.message_len, err.message ? err.message : "");
    } else {
        printf("TTFB=%.1f ms, total=%.1f ms (reused=%" PRIu64 ")\n",
               timing.first_byte_ms, timing.total_ms, timing.connections_reused);
    }
    wp_error_reset(&err);
}
```

### 2. Python (`webai-provider`)

```python
import asyncio
from webaiprovider import (
    AsyncChatGPTWebAIProvider,
    Attachment,
    GenerationEnd,
    OperationEvent,
    OutputDelta,
    ThinkingDelta,
    ThinkingPart,
    WebAIAccount,
    WebAIProviderType,
)


async def main() -> None:
    account = WebAIAccount.from_browser(WebAIProviderType.CHATGPT)
    async with AsyncChatGPTWebAIProvider(account) as provider:
        chat = await provider.chats.create("Code Review", temporary=True)
        chat.hooks.on(OperationEvent.SOURCE_DISCOVERED, lambda ev: print("Source:", ev.source.url))

        op = chat.responses.create(
            "Check this file for potential bugs.",
            attachments=[Attachment.from_path("app.py")],
        )
        async for event in op.stream():
            if isinstance(event, ThinkingDelta):
                print(f"[Thinking] {event.delta}", end="", flush=True)
            elif isinstance(event, OutputDelta):
                print(event.delta, end="", flush=True)
            elif isinstance(event, GenerationEnd):
                print("\n--- Generation finished ---")

        response = await op.wait()
        print("Thinking blocks:", len(response.parts.list(lambda p: isinstance(p, ThinkingPart))))

        await chat.prepare()
        followup = await chat.ask("Fix the first issue with an example.").wait()
        print(followup.text)


asyncio.run(main())
```

### 3. Rust (`webaiprovider`)

Sync (`Client`) and runtime-agnostic async (`AsyncClient` / `ChatStream`, where dropping `ChatStream` early automatically triggers `CancelToken::cancel()`):

```rust
use webaiprovider::{
    AsyncChatSendOptions, AsyncClient, ChatSendOptions, Client, StreamEventKind, ToolKind,
};

pub fn run_stream(client: &Client) -> webaiprovider::Result<()> {
    let opts = ChatSendOptions {
        chat_id: None,
        model: Some("gpt-5"),
        effort: None,
        tool: ToolKind::None,
        temporary: true,
        cancel_token: None,
    };

    let timing = client.chats().send_stream(
        "Explain zero-copy frame parsing in three points.",
        &opts,
        |ev| {
            match ev.kind {
                StreamEventKind::ThinkingDelta => print!("[Thinking] {}", ev.text),
                StreamEventKind::OutputDelta => print!("{}", ev.text),
                StreamEventKind::GenerationEnd => println!("\n--- Generation finished ---"),
                _ => {}
            }
            true // keep streaming; return false to abort with ErrorKind::Cancelled
        },
    )?;

    println!("Total: {:.1} ms (reused={})", timing.total_ms, timing.connections_reused);
    Ok(())
}

pub async fn run_stream_async(client: &AsyncClient) -> webaiprovider::Result<()> {
    let opts = AsyncChatSendOptions {
        model: Some("gpt-5".to_string()),
        temporary: true,
        ..Default::default()
    };
    let mut stream = client.chats().stream("Explain zero-copy frame parsing.", &opts);
    while let Some(item) = stream.next().await {
        let ev = item?;
        if ev.kind == StreamEventKind::OutputDelta {
            print!("{}", ev.text);
        }
    }
    if let Some(timing) = stream.timing() {
        println!("\nTotal: {:.1} ms", timing.total_ms);
    }
    // Zero-friction conversion from existing sync ChatSendOptions (preserves cancel_token)
    // plus one-shot text assembly via `collect_text().await`:
    // let reply = client.chats().stream("Quick ping", &AsyncChatSendOptions::from(&sync_opts)).collect_text().await?;
    Ok(())
}
```

> **Note the callback polarity:** In C, `wp_stream_event_cb` returns `0` to continue and non-zero to abort. In Rust's idiomatic closure `FnMut(StreamEvent) -> bool`, returning `true` continues and `false` aborts (translating automatically to C `1`).

### 4. Node.js (`webaiprovider`)

Node.js provides **two** ergonomic consumption APIs over the non-blocking libuv stream: an ES `async function*` generator (`client.chats.stream`) and a callback-driven `sendStream` (which returns the `TimingSnapshot` once settled):

```js
import { StreamEventKind, ToolKind } from "webaiprovider";

// Option A: async iterator (`for await`)
for await (const ev of client.chats.stream("Explain zero-copy frame parsing.", {
  temporary: true,
  tool: ToolKind.None,
})) {
  if (ev.kind === StreamEventKind.ThinkingDelta) process.stdout.write(`[Thinking] ${ev.text}`);
  else if (ev.kind === StreamEventKind.OutputDelta) process.stdout.write(ev.text);
  else if (ev.kind === StreamEventKind.GenerationEnd) console.log("\n--- Generation finished ---");
}

// Option B: event callback + TimingSnapshot return
const timing = await client.chats.sendStream(
  "Summarize the previous point.",
  (ev) => {
    if (ev.kind === StreamEventKind.OutputDelta) process.stdout.write(ev.text);
    return true; // return false (or throw) to cancel early
  },
  { temporary: true }
);
console.log(`\nFirst byte: ${timing.firstByteMs.toFixed(1)} ms, total: ${timing.totalMs.toFixed(1)} ms`);
```

### Canonical Stream Events & Operation States

Every turn moves `operation_state` through `PENDING (0)` → `PREPARING (1)` → `SENDING (2)` → `STREAMING (3)` → `COMPLETED (4)` | `FAILED (5)` | `CANCELLED (6)`.

| Stream Event (`C` / `Python` / `Rust` / `Node.js`) | Key Payload | Meaning |
| --- | --- | --- |
| `WP_EVENT_THINKING_BEGIN` / `THINKING_BEGIN` / `ThinkingBegin` | `part_id` | Reasoning block started. |
| `WP_EVENT_THINKING_DELTA` / `THINKING_DELTA` / `ThinkingDelta` | `part_id`, `text` (`delta`) | Incremental reasoning text arrived. |
| `WP_EVENT_THINKING_REPLACE` / `THINKING_REPLACE` / `ThinkingReplace` | `part_id`, `text` | Full text of reasoning block replaced. |
| `WP_EVENT_THINKING_END` / `THINKING_END` / `ThinkingEnd` | `part_id`, `text` | Reasoning block closed. |
| `WP_EVENT_OUTPUT_BEGIN` / `OUTPUT_BEGIN` / `OutputBegin` | `part_id` | Visible assistant output block started. |
| `WP_EVENT_OUTPUT_DELTA` / `OUTPUT_DELTA` / `OutputDelta` | `part_id`, `text` (`delta`) | Incremental visible text arrived. |
| `WP_EVENT_OUTPUT_REPLACE` / `OUTPUT_REPLACE` / `OutputReplace` | `part_id`, `text` | Full text of visible output block replaced. |
| `WP_EVENT_OUTPUT_END` / `OUTPUT_END` / `OutputEnd` | `part_id`, `text` | One output block closed (more blocks may follow in the same turn). |
| `WP_EVENT_GENERATION_END` / `GENERATION_END` / `GenerationEnd` | — | Model finished generating content. |
| `WP_EVENT_VERIFICATION_BEGIN` / `VERIFICATION_BEGIN` / `VerificationBegin` | — | Post-generation server reconciliation started. |
| `WP_EVENT_RESPONSE_PARTS_RESOLVED` / `RESPONSE_PARTS_RESOLVED` / `ResponsePartsResolved` | `metadata_json` / `parts` | Final verified part sequence resolved. |
| `WP_EVENT_SOURCE_DISCOVERED` / `SOURCE_DISCOVERED` / `SourceDiscovered` | `metadata_json` / `source` | Citation source discovered. |
| `WP_EVENT_ARTIFACT_DISCOVERED` / `ARTIFACT_DISCOVERED` / `ArtifactDiscovered` | `metadata_json` / `artifact` | Generated image, Canvas doc, or file artifact discovered. |
| `WP_EVENT_RESEARCH_PLAN_READY` / `RESEARCH_PLAN_READY` / `ResearchPlanReady` | `metadata_json` / `plan` | Deep Research plan awaiting approval or started. |
| `WP_EVENT_RESEARCH_PROGRESS` / `RESEARCH_PROGRESS` / `ResearchProgress` | `research_status`, `text` | Deep Research phase update. |
| `WP_EVENT_TOOL_EVENT` / `TOOL_EVENT` / `ToolEvent` | `part_id`, `text`, `metadata_json` | Intermediate tool/connector/plugin call output. |
| `WP_EVENT_STATUS_TERMINAL` / `STATUS_TERMINAL` / `StatusTerminal` | `operation_state`, `metadata_json` | Final terminal signal (`completed`, `failed`, `cancelled`). |

### Timing Metrics (`wp_timing_snapshot_t` / `TimingSnapshot`)

C (`wp_timing_snapshot_t`), Rust (`TimingSnapshot`), and Node.js (`TimingSnapshot`) automatically populate native transport timings (`dns_ms` / `dnsMs`, `tcp_connect_ms` / `tcpConnectMs`, `tls_connect_ms` / `tlsConnectMs`, `ready_ms` / `readyMs`, `first_byte_ms` / `firstByteMs`, `response_wait_ms` / `responseWaitMs`, `total_ms` / `totalMs`, `connections_reused` / `connectionsReused`, `connections_opened` / `connectionsOpened`) whenever a stream finishes. In Python, inspect `response.timing` (`TimingMetrics`) on live sends or opt into `SendTiming` (see [05 · Events, Transport, and Errors](events-transport-and-errors.md)).

[Back to top](#contents)

---

## Cooperative Cancellation & Early Abort

C, Rust, and Node.js support thread-safe hierarchical `CancelToken` trees backed by `curl_multi_wakeup()` so cancelling a parent token aborts an inflight network socket immediately (returning `WP_ERR_CANCELLED` / `ErrorKind::Cancelled` / `OperationCancelledError`) without waiting for read timeouts. You can also abort cleanly from inside the stream callback.

- **C (`C99 ABI`):**
  ```c
  wp_cancel_token_t *parent = NULL, *child = NULL;
  wp_cancel_token_create(NULL, &parent, &err);
  wp_cancel_token_create_child(parent, NULL, &child, &err);
  /* On another thread (e.g., user presses Stop): */
  wp_cancel_token_cancel(parent); /* immediately marks parent + child cancelled & wakes libcurl */
  ```
- **Python (`webai-provider`):**
  Call `operation.cancel()` (or break out of `operation.stream()`, triggering `GeneratorExit` → automatic cancellation). In `async` code, await `operation` completion after cancelling.
- **Rust (`webaiprovider`):**
  ```rust
  let parent = CancelToken::new()?;
  let child = parent.child()?;
  parent.cancel();
  assert!(child.is_cancelled());
  ```
- **Node.js (`webaiprovider`):**
  ```js
  const token = new CancelToken();
  setTimeout(() => token.cancel(), 5000);
  await client.chats.sendStream("Long task", onEvent, { cancelToken: token });
  ```

> **Note:** Even when a client aborts locally, a prompt already accepted by the remote server may remain in remote conversation history.

[Back to top](#contents)

---

## Chat Management & Branching (`C` → `Python` → `Rust` → `Node.js`)

The shared core provides paginated chat listing, JSON inspection, renaming, deleting, and conversation branching (ChatGPT & Gemini; unsupported providers return `WP_ERR_FEATURE_UNAVAILABLE` / `FeatureUnavailable`).

### 1. C (`C99 ABI`)

All owned JSON strings (`wp_owned_str_t`) must be released with `wp_owned_str_free()`:

```c
wp_owned_str_t page_json = {0};
if (wp_chats_list_page(client, WP_STR_LIT(""), 20, &page_json, &err) == WP_OK) {
    printf("Chats page JSON: %.*s\n", (int)page_json.len, page_json.data);
    wp_owned_str_free(&page_json);
}

wp_owned_str_t chat_json = {0};
if (wp_chats_get(client, WP_STR_LIT("<chat_id>"), &chat_json, &err) == WP_OK) {
    wp_owned_str_free(&chat_json);
}

wp_chats_rename(client, WP_STR_LIT("<chat_id>"), WP_STR_LIT("Renamed Chat"), &err);

wp_owned_str_t branched_json = {0};
if (wp_chats_branch(client, WP_STR_LIT("<chat_id>"), WP_STR_LIT("<msg_id>"), &branched_json, &err) == WP_OK) {
    wp_owned_str_free(&branched_json);
}

wp_chats_delete(client, WP_STR_LIT("<chat_id>"), &err);
```

### 2. Python (`webai-provider`)

Python provides typed `Chat` objects and rich collection queries (see detailed Python section below):

```python
recent = await provider.chats.list(limit=20, include_projects=True)
chat, responses = await provider.chats.get_with_responses("<chat_id>", limit=25)
await chat.rename("Renamed Chat")
branched = await chat.branch(responses[-1].remote_id, title="What-If Branch")
await chat.delete()
```

### 3. Rust (`webaiprovider`)

Sync (`Client`) — and identical methods on `AsyncClient` simply with `.await`:

```rust
let page_json = client.chats().list_page(None, 20)?;
let chat_json = client.chats().get("<chat_id>")?;
client.chats().rename("<chat_id>", "Renamed Chat")?;
let branched_json = client.chats().branch("<chat_id>", "<message_id>")?;
client.chats().delete("<chat_id>")?;

// Async equivalent (`AsyncClient`):
// let page_json = async_client.chats().list_page(None, 20).await?;
// let chat_json = async_client.chats().get("<chat_id>").await?;
// async_client.chats().rename("<chat_id>", "Renamed Chat").await?;
// let branched_json = async_client.chats().branch("<chat_id>", "<message_id>").await?;
// async_client.chats().delete("<chat_id>").await?;
```

### 4. Node.js (`webaiprovider`)

```js
const pageJson = await client.chats.listPage("", 20);
const chatJson = await client.chats.get("<chat_id>");
await client.chats.rename("<chat_id>", "Renamed Chat");
const branchedJson = await client.chats.branch("<chat_id>", "<message_id>");
await client.chats.delete("<chat_id>");
```

[Back to top](#contents)

---

## Python High-Level Chat & Operation Guide

The Python SDK adds rich stateful objects (`Chat`/`AsyncChat`, `Message`/`AsyncMessage`, `Response`, `MessageOperation`, `OperationHooks`, `Attachment`) on top of the session.

### Collection Queries (`list`, `find`, `search`, `first`, `last`, `single`) & `get_with_responses`

All Python remote collections (`chats`, `projects`, `responses`, `project.chats`, `project.attachments`) share the same query interface:

- **`provider.chats.create(title="New Chat", *, project=None, temporary=False)`:** Prepares a conversation locally with zero network calls; the remote conversation is created when you send the first message. Passing `temporary=True` skips history persistence, cannot be moved into a project, and suppresses `chat.responses` collection-change events.
- **`list(predicate=None, *, limit=50, include_projects=False)`:** `limit=50` walks pages automatically; `limit=0` returns `[]` with zero network I/O; `limit=None` walks all pages; `include_projects=True` includes project chats.
- **`first(predicate=None)` / `last(predicate=None)` / `single(predicate=None)`:** `first()` requests only 1 item when `predicate=None`; `single()` raises `AmbiguousMatchError` if more than one item matches.
- **`find(query, /, *, exact=False, startswith=False, endswith=False, single=False, last=False, **options)`** and **`search(...)`:** Case-insensitive search by title or ID (substring match by default; at most one positional flag may be `True`).
- **`chats.get(item_id, /, *, include_projects=False, metadata_only=False)`** and **`chats.get_with_responses(item_id, /, *, limit=50, include_projects=False)`:** Opens a chat and up to `limit` recent turns in **one combined history request** (`limit=0` fetches metadata only).

### `chat.ask()`, `prepare()`, `move_to()`, `download()`, `Attachment` & `Message`

- **Sync vs. Async `chat.ask()`:**
  - `Chat.ask(...)` *(sync)* blocks on the caller thread and returns **`Response`** directly.
  - `AsyncChat.ask(...)` *(async)* returns **`AsyncMessageOperation`** (directly awaitable via `await chat.ask(...)`, or inspectable with `.stream()` / `.wait_for()`).
- **`chat.stream(prompt, *, model=None, attachments=None, **metadata)`:** Direct event iterator without manually creating an operation object.
- **`chat.prepare()`:** Pre-warms continuation context under the chat's send lock ahead of the next turn.
- **`chat.move_to(project)`:** Available on ChatGPT, Claude, and Grok. Only ChatGPT additionally supports reassigning between projects and `chat.move_to(None)` to unassign.
- **`chat.download(target)`:** Downloads an `Artifact` or provider `DownloadSource` URL as `bytes` using the SSRF-protected, DNS-pinned, no-redirect downloader.
- **`Attachment` & `Message`:**
  - `Attachment.from_path(path, *, name=None, mime_type=None)`
  - `Attachment.from_bytes(data, name, *, mime_type=None)`
  - `Attachment.from_text(text, name, *, mime_type="text/plain", id=None, metadata=None)`
  - `msg = Message("Check JSON.", attachments=[...]); chat.ask(msg)` — edit later via `msg.edit("Only list schema errors.").wait()`.

### `response.parts`, `sources`, `artifacts`, Edit & Retry (`chat.responses`)

- **`response.text`:** Joins visible `TextPart` blocks with `\n` in provider order (excludes `ThinkingPart` and `ToolPart`).
- **`response.parts`:** Ordered read-only `ResponseParts` containing `ThinkingPart(id, text)`, `ToolPart(id, tool, role, text, content_type, recipient, metadata)`, and `TextPart(id, text)`.
- **`response.sources` / `response.artifacts` / `response.timing` / `response.message`:** Citations, generated files/images (`chat.download(artifact)` or `artifact.read_bytes()` / `artifact.save()`), live timing metrics, and triggering user message.
- **`chat.responses` methods:**

| Method | Parameters | Description |
| --- | --- | --- |
| `create` | `(message, *, model=None, attachments=None, **metadata)` | Prepares a new `MessageOperation` / `AsyncMessageOperation`. |
| `edit` | `(target, new_content, *, model=None, **options)` | Edits an earlier turn while preserving existing attachments. |
| `update` | `(target, *, content=None, model=None, **options)` | Keeps existing content when `content=None` and updates options such as `model`. |
| `retry` | `(target, *, model=None, **options)` | Regenerates a target response with the same or another model. |
| `list` | `(predicate=None, *, limit=50, fresh=False)` | Lists history (concurrent async calls share one fetch unless `fresh=True`). |
| `delete` | `(target)` | Deletes unsent local draft messages only; persisted remote turns raise `UnsupportedOperationError`. |

### `wait_for()`, Stream Pausing, `op.cancel()`, and `chat.hooks`

`operation.response`, `response.parts`, and `chat.responses` materialize immediately when `GENERATION_END` fires; trailing `ResponsePartsResolved`, `SourceDiscovered`, or `ArtifactDiscovered` updates reconcile onto that same `Response` instance in place. Always confirm completion via `wait()` or `STATUS_TERMINAL`.

```python
from webaiprovider import OperationEvent

operation = chat.responses.create("Summarize the result in three points.")
generated = await operation.wait_for(OperationEvent.GENERATION_END, timeout=5.0)
if generated is not None:
    print("Generation finished; waiting for verification...")

first_think = await operation.wait_for(OperationEvent.THINKING_BEGIN, timeout=5.0)
if first_think is not None:
    second_think = await operation.wait_for(
        OperationEvent.THINKING_BEGIN, after=first_think, timeout=5.0
    )

response = await operation.wait()
```

- **`timeout`:** Bounds native polling in seconds (`NaN` rejected). Returns `None` if expired without emitting the event. On built-in synchronous HTTP streams, a timeout parks the open stream so you can resume later with `wait()`, `stream()`, or another `wait_for()` (resume or cancel a parked sync send before mutating the same chat on that thread).
- **Persistent Hooks (`chat.hooks` & `provider.hooks`):** Register callbacks with `on(event_name, handler)`, `before()`, `on_success()`, `on_error()`, `on_cancelled()`, and `on_finally()`. Hook return values accumulate in `operation.hook_results`.

[Back to top](#contents)

---

[← Previous: 01 · Getting Started and Accounts](getting-started.md) · **Next:** [03 · Models and Projects →](models-and-projects.md)
