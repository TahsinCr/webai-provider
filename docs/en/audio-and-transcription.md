[← Previous: 06 · Tools and Deep Research](tools-and-deep-research.md) · [Documentation Map](README.md) · [Next: 08 · Quick API Reference →](api-reference.md)

# 07 · Audio and Speech-to-Text (`provider.audio`)

> **Added in v2.3.0:** Zero-dependency speech-to-text (`Capability.TRANSCRIBE` and `provider.audio`) across ChatGPT, Claude, Gemini, and Grok was introduced in `v2.3.0`.

Transcribe recorded audio (`bytes`, `Path`, or binary streams) and live microphone streams across **ChatGPT**, **Claude**, **Gemini**, and **Grok** using your existing web sessions—with zero extra runtime dependencies.

> **Scope note:** Speech-to-text uses the web dictation/STT endpoints exposed by each provider's web client. Availability, rate limits, and usage quotas depend on your provider account tier. Microphone capture itself is intentionally outside `webai-provider` so applications stay free of native PortAudio dependencies; pass any PCM16/WAV/container chunks from your UI or capture library.

---

## Contents

- [Quick Start (File or Bytes)](#quick-start-file-or-bytes)
- [Live Chunk Streaming and Interactive Sessions](#live-chunk-streaming-and-interactive-sessions)
- [Local Inspection, Validation, and Limits](#local-inspection-validation-and-limits)
- [Provider Comparison and Limits](#provider-comparison-and-limits)
- [Provider-Specific Options](#provider-specific-options)
- [Error Handling and Cancellation](#error-handling-and-cancellation)

---

## Quick Start (File or Bytes)

### Asynchronous (`AsyncWebAIProvider`)

```python
import asyncio
from pathlib import Path

from webaiprovider import AsyncClaudeWebAIProvider, WebAIAccount, WebAIProviderType


async def main() -> None:
    account = WebAIAccount.from_browser(WebAIProviderType.CLAUDE)
    async with AsyncClaudeWebAIProvider(account) as provider:
        result = await provider.audio.transcribe(
            Path("voice-note.wav"),
            language="en",
        )
        print(result.text)


asyncio.run(main())
```

### Synchronous (`WebAIProvider`)

```python
from pathlib import Path

from webaiprovider import ChatGPTWebAIProvider, WebAIAccount, WebAIProviderType

account = WebAIAccount.from_browser(WebAIProviderType.CHATGPT)
with ChatGPTWebAIProvider(account) as provider:
    result = provider.audio.transcribe(Path("voice-note.wav"), language="tr")
    print(result.text)
```

For WAV inputs, sample rate, channel count, and duration are automatically read from the RIFF header. Multi-channel PCM/WAV audio is automatically downmixed to mono; Gemini also automatically resamples WAV/PCM16 inputs to 16 kHz mono WAV before uploading.

[Back to top](#contents)

---

## Live Chunk Streaming and Interactive Sessions

### `transcribe_stream(chunks, ...)`

Yields incremental `TranscriptionEvent` values (`session_started`, `speech_started`, `partial`, `final`, `speech_stopped`, `done`, `warning`) as soon as partial or finalized text arrives from the provider:

```python
async for event in provider.audio.transcribe_stream(
    mic_pcm16_chunks(),
    format="pcm16",
    sample_rate=16000,
    language="en",
):
    if event.type in ("partial", "final"):
        print(event.text)
```

### `session(...)`

Use `provider.audio.session(...)` when your UI controls microphone start, push-to-talk chunk submission, commit (`finish()`), or abort (`cancel()`):

```python
async with provider.audio.session(format="pcm16", sample_rate=16000, language="en") as sess:
    await sess.send(pcm_chunk_1)
    await sess.send(pcm_chunk_2)
    result = await sess.finish()
    print(result.text)
```

Leaving the `with` / `async with` block before `finish()` automatically calls `cancel()`, closing the transport cleanly without waiting for server drain.

[Back to top](#contents)

---

## Local Inspection, Validation, and Limits

You can inspect local audio metadata and validate provider limits *before* opening a remote connection:

```python
limits = provider.audio.limits
info = provider.audio.inspect(Path("recording.wav"))
validated = provider.audio.validate(Path("recording.wav"))
```

- `inspect(audio, *, format=None, sample_rate=None, channels=None) -> AudioInfo`: detects container magic bytes (`WAV`, `WEBM_OPUS`, `OGG_VORBIS`, `OPUS`, `MP4_AAC`, or `PCM16`), reads WAV headers, and computes `duration_seconds`.
- `validate(...) -> AudioInfo`: enforces `provider.audio.limits` (supported formats, `max_bytes`, `max_duration_seconds`) and raises `AudioValidationError` on invalid, empty, corrupt, or oversized inputs.

[Back to top](#contents)

---

## Provider Comparison and Limits

All four providers expose `Capability.TRANSCRIBE` and real-time streaming over the shared `provider.audio` API:

| Provider | Transport | Supported Formats | Default Rate & Client Limits | Language & Context |
| --- | --- | --- | --- | --- |
| **ChatGPT** | WebSocket | `pcm16`, `wav` | `16000 Hz` · `300 s` / `4 MiB` *(30 s/utterance)* | Hint: Yes · Context: Yes |
| **Claude** | WebSocket | `pcm16`, `wav`, `opus` | `16000 Hz` · `600 s` | Hint: Yes · Context: Yes |
| **Gemini** | WebChannel + S3 | `pcm16`, `wav`, `webm_opus`, `ogg_vorbis`, `mp4_aac` | `16000 Hz` *(auto-resampled)* · `210 s` / `30 s` silence | Hint: Yes *(ZH mapped)* · Context: No |
| **Grok** | WebSocket | `pcm16`, `wav` | `16000 Hz` · No client duration/size cap | Auto-detected · Context: No |

### Endpoints & Account Notes

- **Endpoints:** ChatGPT (`wss://chatgpt.com/backend-api/dictation/stream`), Claude (`wss://claude.ai/api/ws/speech_to_text/voice_stream`), Gemini (`speechs3proto2-pa.clients6.google.com/s3web/prod/streaming/channel`), Grok (`wss://grok.com/ws/v1/stt`).

- **ChatGPT, Claude, Gemini, Grok:** Server-side rate limiting, concurrent stream caps, and overall dictation quotas are governed dynamically by your web account tier and server enforcement (`RateLimited` is raised when throttled).
- **Claude `4421` Fallback:** If Claude refuses the initial `speech_backend=claudeai-speech` dial (`4421`), `ClaudeAudio` / `AsyncClaudeAudio` automatically redials once without `speech_backend` and replays buffered audio (up to 640 KB).
- **Gemini Auth & Live Partials:** Reads `SAPISID` cookies (`SAPISIDHASH`) plus `VVlN6d` (`X-Goog-Api-Key`) and `QrtxK` (`X-Goog-AuthUser`) extracted automatically during Gemini bootstrap. Since `v2.3.1`, live streaming uses the `intelligent-dictation` S3 service with `field 41 = 1` and background chunk coalescing (`~240 ms` / `8 KiB`) for real-time word-by-word `partial` events.

[Back to top](#contents)

---

## Provider-Specific Options

Calling `transcribe()`, `transcribe_stream()`, or `session()` on concrete provider classes (`provider.audio` on `ChatGPTWebAIProvider`, `ClaudeWebAIProvider`, `GeminiWebAIProvider`, `GrokWebAIProvider`, and their `Async*` equivalents) exposes typed provider-specific parameters:

- **ChatGPT (`ChatGPTAudio` / `AsyncChatGPTAudio`):**
  - `conversation_id: str | None`, `parent_message_id: str | None`
  - `vad_threshold: float = 0.5`, `prefix_padding_ms: int = 300`, `silence_duration_ms: int = 500`
  - `transcript_delivery_mode: Literal["segment", "final_only"] = "segment"`
  - `use_v2_stream: bool = False` *(switches to `/backend-api/dictation/v2/stream`)*
- **Claude (`ClaudeAudio` / `AsyncClaudeAudio`):**
  - `endpointing_ms: int = 300`, `utterance_end_ms: int = 1000`
  - `stt_provider: str = "deepgram-nova3"`
  - `conversation_id: str | None`, `organization_uuid: str | None`
  - `use_conversation_engine: bool = True`
- **Gemini (`GeminiAudio` / `AsyncGeminiAudio`):**
  - `locale: str | None = None`
  - `silence_timeout_seconds: float = 30.0`
  - `auth_user: str | None = None` *(defaults to `QrtxK` from `WIZ_global_data`)*
- **Grok (`GrokAudio` / `AsyncGrokAudio`):**
  - `model: str = "grok-voice-transcribe-2.0"` *(also supports `"grok-stt-2-fast"`)*
  - `endpointing_ms: int = 400`, `vad_threshold: float = 0.5`, `interim_results: bool = True`

[Back to top](#contents)

---

## Error Handling and Cancellation

| Exception | When Raised |
| --- | --- |
| `AudioValidationError` *(subclass of `ContentError`)* | Empty input, malformed WAV, unaligned PCM16 bytes, unsupported format, invalid parameter, or exceeded `max_bytes` / `max_duration_seconds`. |
| `TranscriptionError` *(subclass of `WebAIProviderError`)* | Remote STT/dictation error frame (`session.error`, `transcript.failed`, `TranscriptError`, Gemini S3 status `2`) or unexpected transport/protocol failure. Carries `.provider`, `.code`, and `.fatal`. |
| `AccountPaused` | Missing/expired session cookies, missing ChatGPT `accessToken`, or remote HTTP `401`/`403` rejection. |
| `RateLimited` | Remote quota, rate limit, or concurrency throttling (`429` / server error codes). |
| `FeatureUnavailable` | Provider does not support `Capability.TRANSCRIBE`. |

[Back to top](#contents)

---

[← Previous: 06 · Tools and Deep Research](tools-and-deep-research.md) · [Documentation Map](README.md) · **Next:** [08 · Quick API Reference →](api-reference.md)
