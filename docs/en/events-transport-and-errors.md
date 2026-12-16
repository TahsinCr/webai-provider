[← Previous: 04 · Provider Guides](provider-guides.md) · [Documentation Map](README.md) · [Next: 06 · Tools and Deep Research →](tools-and-deep-research.md)

# 05 · Errors, Transport, Frame Decoders, Events, and Performance

This chapter covers unified error classification and safe retry rules, low-level origin-scoped HTTP/WebSocket transport, incremental SSE/JSPB frame decoding, bounded LZ4 & `Retry-After` helpers, C custom allocators (`wp_allocator_t`), Python's `EventBus`, and offline native benchmarking.

---

## Contents

- [Error Taxonomy and Safe Recovery (`C` → `Python` → `Rust` → `Node.js`)](#error-taxonomy-and-safe-recovery-c--python--rust--nodejs)
  - [Cross-Language Error Table](#cross-language-error-table)
  - [Safe Mutation & Rate-Limit Recovery Rule](#safe-mutation--rate-limit-recovery-rule)
- [Origin-Scoped HTTP & WebSocket Transport](#origin-scoped-http--websocket-transport)
  - [C99 Native Transport, `wp_transport_vtable_t` & WebSockets (`wp_ws_*`)](#c99-native-transport-wp_transport_vtable_t--websockets-wp_ws_)
  - [Python `provider.transport` (`TransportConfig`, `HTTPTransport`, `HttpSession`)](#python-providertransport-transportconfig-httptransport-httpsession)
  - [Rust & Node.js Client Transport Configuration](#rust--nodejs-client-transport-configuration)
- [Incremental Frame Decoders (`C` → `Python` → `Rust` → `Node.js`)](#incremental-frame-decoders-c--python--rust--nodejs)
  - [`SseDecoder` (`SSEFrameDecoder`)](#ssedecoder-sseframedecoder)
  - [`JspbDecoder` (`JSPBFrameDecoder`)](#jspbdecoder-jspbframedecoder)
- [Shared Utilities: LZ4, `Retry-After`, Sentinel & C Allocators](#shared-utilities-lz4-retry-after-sentinel--c-allocators)
- [Python Event Bus (`provider.events` — `EventBus` / `AsyncEventBus`)](#python-event-bus-providerevents--eventbus--asynceventbus)
- [Diagnostics & Native Benchmarks](#diagnostics--native-benchmarks)

---

## Error Taxonomy and Safe Recovery (`C` → `Python` → `Rust` → `Node.js`)

Every binding maps failures into the same canonical domain taxonomy carrying diagnostic metadata (`http_status`, `retry_after`, `message_submitted` tristate, missing `capability`, `provider`, and error `code`):

### Cross-Language Error Table

| Group | C99 Range | Base Exception / `ErrorKind` | Role |
| --- | --- | --- | --- |
| **Core** | `WP_ERR_INVALID_ARG` .. `AMBIGUOUS_MATCH` | `OperationCancelledError` / `Cancelled` | Contract, state, and cancel checks |
| **Network / Stream** | `WP_ERR_PROVIDER` .. `COMPATIBILITY` | `WebAIProviderError` / `Provider` | Transport, decode, and pre-send status |
| **Auth / Quotas** | `WP_ERR_AUTH` .. `PROMPT_TOO_LONG` | `AuthenticationError` / `RateLimited` | Sessions, capability gates, and limits |
| **Content / Audio** | `WP_ERR_CONTENT` .. `TRANSCRIPTION` | `ContentError` / `TranscriptionError` | Local validation and STT error frames |
| **Browser Add-on** | `WP_ERR_PROFILE` .. `INVALID_RESULT` | `ProfileError` / `Profile` | Keyring, DB lock, decrypt, CDP timeout |

#### Error Variants by Group

- **Core:**
  - *C99 (`wp_status_t`):* `WP_ERR_INVALID_ARG`, `WP_ERR_INVALID_STATE`, `WP_ERR_CONFIGURATION`, `WP_ERR_CANCELLED`, `WP_ERR_UNSUPPORTED_OPERATION`, `WP_ERR_AMBIGUOUS_MATCH`
  - *Python / Node.js:* `OperationCancelledError`, `ConfigurationError`, `UnsupportedOperationError`, `AmbiguousMatchError`
  - *Rust (`ErrorKind`):* `InvalidArg`, `InvalidState`, `Configuration`, `Cancelled`, `UnsupportedOperation`, `AmbiguousMatch`
  - *Details:* Local contract violations, invalid state transitions, or cooperative cancellation.
- **Network / Stream:**
  - *C99:* `WP_ERR_PROVIDER`, `WP_ERR_REQUEST_NOT_SENT`, `WP_ERR_STREAM`, `WP_ERR_FRAME_DECODE`, `WP_ERR_REMOTE_NOT_FOUND`, `WP_ERR_COMPATIBILITY`
  - *Python / Node.js:* `WebAIProviderError`, `RequestNotSentError`, `StreamError`, `FrameDecodeError`, `RemoteNotFound`, `CompatibilityError`
  - *Rust:* `Provider`, `RequestNotSent`, `Stream`, `FrameDecode`, `RemoteNotFound`, `Compatibility`
  - *Details:* `RequestNotSent` confirms the payload never reached the server (`message_submitted == false`).
- **Auth / Quotas:**
  - *C99:* `WP_ERR_AUTH`, `WP_ERR_ACCOUNT_PAUSED`, `WP_ERR_FEATURE_UNAVAILABLE`, `WP_ERR_RATE_LIMITED`, `WP_ERR_CHAT_RATE_LIMIT`, `WP_ERR_PROMPT_TOO_LONG`
  - *Python / Node.js:* `AuthenticationError`, `AccountPaused`, `FeatureUnavailable`, `RateLimited`, `ChatRateLimit`, `PromptTooLong`
  - *Rust:* `Authentication`, `AccountPaused`, `FeatureUnavailable`, `RateLimited`, `ChatRateLimit`, `PromptTooLong`
  - *Details:* `RateLimited` carries `retry_after`; `FeatureUnavailable` carries `capability`.
- **Content / Audio:**
  - *C99:* `WP_ERR_CONTENT`, `WP_ERR_AUDIO_VALIDATION`, `WP_ERR_TRANSCRIPTION`
  - *Python / Node.js:* `ContentError`, `AudioValidationError`, `TranscriptionError`
  - *Rust:* `Content`, `AudioValidation`, `Transcription`
  - *Details:* Local media validation failures or remote STT/dictation error frames (`fatal`).
- **Browser Add-on:**
  - *C99:* `WP_ERR_PROFILE` through `WP_ERR_PROFILE_INVALID_RESULT`
  - *Python / Node.js:* `ProfileError` base plus `ProfileNotFoundError`, `ProfileSessionNotFoundError`, `ProfileDependencyError`, `ProfilePermissionError`, `ProfileDatabaseError`, `ProfileKeyringError`, `ProfileDecryptionError`, `ProfileTimeoutError`, `ProfileInvalidResultError`
  - *Rust:* `Profile`, `ProfileNotFound`, `ProfileSessionNotFound`, `ProfileDependency`, `ProfilePermission`, `ProfileDatabase`, `ProfileKeyring`, `ProfileDecryption`, `ProfileTimeout`, `ProfileInvalidResult`
  - *Details:* OS keyring, cookie DB lock, decryption, or CDP timeout failures.

### Safe Mutation & Rate-Limit Recovery Rule

> **No blind mutation retries:** Neither `libwebaiprovider` nor `webai-provider` ever auto-retries HTTP `429` (`RateLimited`) or `POST` chat/project mutations. Only idempotent `GET` reads retry transient connection hiccups. Before re-sending a prompt after a failure, inspect `message_submitted` (`WP_TRISTATE_FALSE` / `False` / `Some(false)` / `false`) or catch `RequestNotSentError`.

#### 1. C (`C99 ABI`)

```c
wp_error_t err;
wp_error_init(&err);
wp_status_t rc = wp_chats_send_stream(client, &opts, on_event, NULL, &timing, &err);
if (rc == WP_ERR_RATE_LIMITED && err.retry_after_ms >= 0 && err.message_submitted == WP_TRISTATE_FALSE) {
    printf("Safe to retry after %" PRId64 " ms\n", err.retry_after_ms);
} else if (rc == WP_ERR_REQUEST_NOT_SENT) {
    printf("Request never reached server; safe to retry.\n");
} else if (rc == WP_ERR_FEATURE_UNAVAILABLE) {
    printf("Unsupported capability: %s\n", wp_capability_name((wp_capability_t)err.capability));
}
wp_error_reset(&err);
```

#### 2. Python (`webai-provider`)

```python
from webaiprovider import AccountPaused, FeatureUnavailable, RateLimited, RequestNotSentError

try:
    response = chat.ask("Hello")
except RateLimited as err:
    if err.retry_after is not None and err.message_submitted is False:
        print(f"Safe to retry in {err.retry_after}s")
except RequestNotSentError:
    print("Request did not reach server; safe to retry.")
except AccountPaused:
    print("Session expired or paused; re-authenticate.")
except FeatureUnavailable as err:
    print(f"Unsupported capability: {err.capability.value}")
```

#### 3. Rust (`webai-provider`)

```rust
use webaiprovider::ErrorKind;

if let Err(err) = client.chats().send_stream("Hello", &opts, |_| true) {
    match err.kind {
        ErrorKind::RateLimited if err.message_submitted == Some(false) => {
            println!("Rate limited; retry_after={:?}", err.retry_after);
        }
        ErrorKind::RequestNotSent => println!("Never reached server; safe to retry"),
        ErrorKind::AccountPaused => println!("Re-authentication needed"),
        ErrorKind::FeatureUnavailable => println!("Missing capability: {:?}", err.capability),
        _ => eprintln!("Error [{}]: {}", err.code, err.message),
    }
}
```

#### 4. Node.js (`webai-provider`)

```js
import { AccountPaused, FeatureUnavailable, RateLimited, RequestNotSentError } from "webai-provider";

try {
  for await (const ev of client.chats.stream("Hello")) { /* ... */ }
} catch (err) {
  if (err instanceof RateLimited && err.retryAfter !== null && err.messageSubmitted === false) {
    console.log(`Safe to retry after ${err.retryAfter}s`);
  } else if (err instanceof RequestNotSentError) {
    console.log("Request never reached server; safe to retry.");
  } else if (err instanceof AccountPaused) {
    console.log("Session needs re-authentication.");
  } else if (err instanceof FeatureUnavailable) {
    console.log("Missing capability:", err.capability);
  }
}
```

[Back to top](#contents)

---

## Origin-Scoped HTTP & WebSocket Transport

Across C and Python, direct transport operations are strictly bound to the client's configured origin: paths must start with `/`, while absolute URLs, `//` protocol-relative URLs, path traversal (`..`, `\`, `#fragment`), forged `Host` headers, private/loopback DNS targets (unless explicitly allowed for local testing), and redirects are rejected before sending packets. DNS resolution is pinned per transfer to block DNS-rebinding SSRF.

### C99 Native Transport, `wp_transport_vtable_t` & WebSockets (`wp_ws_*`)

The C99 header `include/webaiprovider/transport.h` exposes direct access to the native `libcurl` HTTP and WebSocket engines, plus a `wp_transport_vtable_t` extension interface if you inject a custom platform HTTP stack (such as `NSURLSession` on iOS or Cronet/OkHttp on Android):

- **Direct HTTP (`wp_transport_t`):**
  - `wp_transport_create` / `wp_transport_destroy`
  - `wp_transport_origin(transport)`
  - `wp_transport_send` / `wp_transport_stream` (`wp_http_request_t`, `wp_http_response_t`, `wp_http_head_t`)
  - `wp_transport_record_rate_limit` *(cooldowns are isolated per transport/account so one throttled account never blocks sibling accounts on the same provider)*
- **Native WebSockets (`wp_ws_t`):**
  - `wp_ws_connect`, `wp_ws_send` (`wp_ws_frame_flags_t`), `wp_ws_recv`, `wp_ws_close`, `wp_ws_destroy`

### Python `provider.transport` (`TransportConfig`, `HTTPTransport`, `HttpSession`)

Every Python provider exposes `provider.transport` for origin-scoped `send()`, JSON `request()`, and incremental `stream()` calls sharing the provider's connection pool and cookies:

```python
from webaiprovider import AsyncClaudeWebAIProvider, WebAIAccount, WebAIProviderType
from webaiprovider.transport import AsyncHttpSession, TransportConfig

account = WebAIAccount.from_browser(WebAIProviderType.CLAUDE)
transport = AsyncHttpSession(
    "https://claude.ai",
    account.store(),
    "sessionKey",
    config=TransportConfig(timeout=(10.0, 30.0), max_stream_bytes=64 * 1024 * 1024),
)

async with AsyncClaudeWebAIProvider(account, transport=transport) as provider:
    resp = await provider.transport.send("GET", "/api/bootstrap", check_status=False)
    data = await provider.transport.request("GET", "/api/organizations", params={"limit": 10})
    async with provider.transport.stream("POST", "/api/path", json={}) as stream:
        async for chunk in stream.aiter_bytes():
            ...
```

| Python Class | Mode & Role |
| --- | --- |
| `AsyncTransport` / `Transport` | Native-backed transport configuration interfaces (`send`, `stream`, `close`) |
| `AsyncHTTPTransport` / `HTTPTransport` | Origin-pinned native `libcurl` HTTP/2+TLS transport wrapper |
| `AsyncHttpSession` / `HttpSession` | Origin-pinned native `libcurl` HTTP + cookie session transport wrapper |

- Default `TransportConfig`: `timeout=(10.0, 50.0)`, `max_response_bytes=64 MiB`, `max_stream_bytes=None` *(unbounded unless explicitly set)*.
- Always exit `stream()` contexts promptly when stopping early so underlying responses and workers are released. Use `inherit_headers=False` when calling auth-refresh endpoints without inheriting session headers. `client_factory` clients are closed with the transport; `client_getter` borrowed clients stay owned by their caller.

### Rust & Node.js Client Transport Configuration

In Rust (`ClientOptions`) and Node.js (`Client` options), configure transport policies directly when creating a `Client`:

- **Rust (`ClientOptions`):** `origin_override`, `allow_private_ips` (`false`), `verify_tls` (`true`), `connect_timeout_ms`, `read_timeout_ms`, `proxy_url`.
- **Node.js (`new Client(runtime, account, options)`):** `originOverride`, `allowPrivateIps` (`false`), `verifyTls` (`true`), `connectTimeoutMs`, `readTimeoutMs`.

[Back to top](#contents)

---

## Incremental Frame Decoders (`C` → `Python` → `Rust` → `Node.js`)

Frame decoders are completely decoupled from HTTP so you can feed arbitrary byte slices (`CR`, `LF`, `CRLF`, split multi-byte UTF-8 sequences, multiline `data:` fields, UTF-16 surrogate-pair JSPB lengths) deterministically. In Python, `SSEFrameDecoder` and `JSPBFrameDecoder` automatically delegate to `webaiprovider._core` when compiled.

### `SseDecoder` (`SSEFrameDecoder`)

Preserves `event`, `data`, optional `id`, and numeric `retry` hints with bounded memory (`max_event_bytes = 2_000_000`, `max_data_lines = 65_536` by default):

#### 1. C (`C99 ABI`)

```c
static int on_sse_frame(const wp_sse_frame_t *frame, void *userdata) {
    (void)userdata;
    printf("event=%.*s data=%.*s\n",
           (int)frame->event.len, frame->event.data,
           (int)frame->data.len, frame->data.data);
    return 0;
}

wp_sse_config_t cfg = {
    .struct_size = sizeof(cfg),
    .max_event_bytes = 2000000,
    .max_data_lines = 65536,
    .strict_utf8 = 0,
};
wp_sse_decoder_t *sse = NULL;
wp_sse_decoder_create(&cfg, NULL, &sse, &err);
wp_sse_decoder_feed(sse, (wp_bytes_view_t){(const uint8_t *)chunk, chunk_len}, 1, on_sse_frame, NULL, &err);
wp_sse_decoder_destroy(sse);
```

#### 2. Python (`webaiprovider.transport.frames`)

```python
from webaiprovider.transport.frames import SSEFrameDecoder

decoder = SSEFrameDecoder(max_event_bytes=4 * 1024 * 1024)
with provider.transport.stream("POST", "/backend-api/conversation", json=body) as s:
    for frame in decoder.decode(s.iter_bytes()):  # or decoder.decode_async(s.aiter_bytes())
        if frame.data == "[DONE]":
            break
        print(frame.event, len(frame.data))
```

#### 3. Rust (`webaiprovider::SseDecoder`)

```rust
use webaiprovider::SseDecoder;

let mut sse = SseDecoder::new()?; // or SseDecoder::with_limits(max_bytes, max_lines, strict_utf8)
let _ = sse.feed(b"\xEF\xBB\xBFevent: delta\r", false)?;
for frame in sse.feed(b"\ndata: hello\n\n", true)? {
    println!("{} -> {}", frame.event, frame.data);
}
```

#### 4. Node.js (`webaiprovider.SseDecoder`)

```js
import { SseDecoder } from "webai-provider";

const sse = new SseDecoder({ maxEventBytes: 2_000_000, maxDataLines: 65_536, strictUtf8: false });
sse.feed(Buffer.from("\ufeffevent: delta\r"), false);
for (const frame of sse.feed(Buffer.from("\ndata: hello\n\n"), true)) {
  console.log(frame.event, frame.data);
}
```

### `JspbDecoder` (`JSPBFrameDecoder`)

Decodes length-prefixed JSON/JSPB frames counted in UTF-16 code units (passing `final_chunk = true` detects truncated trailing packets as `WP_ERR_FRAME_DECODE` / `FrameDecodeError`):

- **C:** `wp_jspb_decoder_create(&cfg, alloc, &dec, &err)` + `wp_jspb_decoder_feed(dec, bytes, final_chunk, cb, ctx, &err)` + `wp_jspb_decoder_destroy(dec)`
- **Python:** `JSPBFrameDecoder(prefix=")]}'\n\n", max_frame_units=8 * 1024 * 1024, length_includes_separator=True)` + `.feed(chunk, final=...)`
- **Rust:** `JspbDecoder::new(")]}'\n\n", 8 * 1024 * 1024, true)?` + `.feed(chunk, final_chunk)?`
- **Node.js:** `new JspbDecoder({ prefix: ")]}'\n\n", maxFrameUnits: 8 * 1024 * 1024, lengthIncludesSeparator: true })` + `.feed(chunk, finalChunk)`

[Back to top](#contents)

---

## Shared Utilities: LZ4, `Retry-After`, Sentinel & C Allocators

- **Bounded LZ4 Compression / Decompression** *(also backs Firefox `.jsonlz4` session cookie decompression in Python)*:
  - **C:** `wp_lz4_compress` / `wp_lz4_decompress` *(rejects output exceeding caller `max_output_len` with `WP_ERR_BUFFER_TOO_SMALL`)*
  - **Rust:** `lz4_compress(bytes)` / `lz4_decompress(bytes, max_output_len)`
  - **Node.js:** `lz4Compress(buf)` / `lz4Decompress(buf, maxOutputLen)`
- **HTTP `Retry-After` Header Parser** *(handles delta-seconds and IMF-fixdate HTTP timestamps)*:
  - **C:** `wp_retry_after_parse`
  - **Python:** `parse_retry_after(value)` *(via `webaiprovider.transport`)*
  - **Rust:** `parse_retry_after_ms(value, now_epoch_ms)`
  - **Node.js:** `parseRetryAfterMs(value, nowMs)`
- **ChatGPT Sentinel Primitives:**
  - **C:** `wp_sentinel_fnv1a_utf8`, `wp_sentinel_solve_pow`, `wp_sentinel_pow_result_free`
  - **Rust:** `sentinel_fnv1a_utf8(input)`
  - **Node.js:** `sentinelFnv1aUtf8(input)`
- **Custom Memory Allocators (`C99 ABI`):**
  Pass a `wp_allocator_t` *(with custom `alloc`, `realloc`, `free`, `userdata`)* when creating `wp_runtime_t`, `wp_cancel_token_t`, `wp_sse_decoder_t`, or `wp_jspb_decoder_t` to route all native heap allocations through an arena, jemalloc/mimalloc, or deterministic leak tracker (`benchmarks/bench_common.c` demonstrates exact byte/block tracking). Passing `NULL` defaults to system `malloc`/`realloc`/`free`.

[Back to top](#contents)

---

## Python Event Bus (`provider.events` — `EventBus` / `AsyncEventBus`)

In Python, `WebAIProvider` (`EventBus`) and `AsyncWebAIProvider` (`AsyncEventBus`) built on `flowevent` emit structured `EventEnvelope` notifications with `ErrorPolicy.ISOLATE` so a failing listener never breaks other subscribers or core requests.

- **Privacy guarantee:** `EventEnvelope` NEVER carries message text, file contents, or secrets — only account IDs, resource IDs, sequence numbers, action names, and item IDs in `metadata["payload"]`.

```python
from webaiprovider import EventEnvelope, EventFilter

sub = provider.events.subscribe(
    lambda env: print(env.metadata["sequence"], env.event, env.metadata["payload"]),
    event_filter=EventFilter(
        event_type=EventEnvelope,
        predicate=lambda env: env.event in ("collection.read.completed", "collection.changed"),
    ),
)
sub.unsubscribe()
```

| Event Group | Emitted When | Key Payload Fields |
| --- | --- | --- |
| `provider.opening` / `opened` / `open_failed` | Session open transitions | `error_type` *(on fail)* |
| `provider.closing` / `closed` / `close_failed` | Session close transitions | `error_type` *(on fail)* |
| `collection.read.completed` | Per successful remote page read | `collection`, `operation`, `items` |
| `collection.changed` | Confirmed create / update / delete | `collection`, `action`, `items` |
| `chat.prepared` / `created` / `branched` / `moved` | Conversation lifecycle mutations | Title or target IDs |
| `chat.send.started` / `completed` / `cancelled` / `failed` | Turn execution states | `message_id` / `error_type` |
| `project.created` / `updated` / `deleted` | Project mutations | `title` *(created / updated)* |
| `project.attachment.added` / `removed` | Project file/text mutations | `attachment_id`, `kind` |

#### Event Payload Keys (`metadata["payload"]`)

- `provider.open_failed` / `provider.close_failed` / `chat.send.failed`: `{"error_type"}`
- `collection.read.completed`: `{"collection", "operation", "items", "complete", "include_projects", "started_ns"}`
- `collection.changed`: `{"collection", "action", "items", "confirmed_ns"}`
- `chat.send.completed`: `{"message_id"}`
- `project.created` / `project.updated`: `{"title"}`
- `project.attachment.added` / `removed`: `{"attachment_id", "kind"}` / `{"attachment_id"}`

[Back to top](#contents)

---

## Diagnostics & Native Benchmarks

- **Python Opt-in `SendTiming`:**
  Records step durations and counters around operations without logging prompt text or credentials:
  ```python
  from webaiprovider.core.timing import SendTiming, use_send_timing

  timing = SendTiming(provider.id)
  with use_send_timing(timing):
      resp = await provider.ask("Hello")
  durations_ms, counters = timing.snapshot()
  ```
- **Pure C99 Offline Benchmark & Invariant Suite (`wp_benchmarks`):**
  Replaced legacy Python/`pyperf` benchmarks in `v3.0.0`. Exercises frames, LZ4 compression, Sentinel, auth policies, loopback transport + SSRF guards, all 4 native provider engines, 4-thread concurrent streaming + `CancelToken` leak assertions, and `browser_auth` SQLite extraction. See [benchmarks/README.md](../../benchmarks/README.md).

[Back to top](#contents)

---

[← Previous: 04 · Provider Guides](provider-guides.md) · **Next:** [06 · Tools and Deep Research →](tools-and-deep-research.md)
