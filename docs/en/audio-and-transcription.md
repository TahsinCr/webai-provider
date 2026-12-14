[← Previous: 06 · Tools and Deep Research](tools-and-deep-research.md) · [Documentation Map](README.md) · [Next: 08 · Quick API Reference →](api-reference.md)

# 07 · Audio and Speech-to-Text (`audio.limits`, `wp_audio_*`, `provider.audio`)

Transcribe recorded audio (`bytes`, `Path`, or binary streams) and live microphone chunks across **ChatGPT**, **Claude**, **Gemini**, and **Grok** using your existing web sessions—with zero extra PortAudio/audio runtime dependencies.

> **Scope across bindings (`v3.0.0`):** **C (`C99 ABI`)**, **Rust**, and **Node.js** expose unified provider dictation limit inspection (`audio.limits` JSON) and C provides native WebSocket/audio-stream primitives (`wp_audio_open_stream` + `wp_ws_*`). The **Python (`webai-provider`) SDK** additionally provides the complete high-level speech-to-text stack (`transcribe()`, `transcribe_stream()`, interactive push-to-talk `session()`, `inspect()`, and `validate()`). Availability and quotas depend on your provider account tier.

---

## Contents

- [Inspecting Provider Audio Limits (`C` → `Python` → `Rust` → `Node.js`)](#inspecting-provider-audio-limits-c--python--rust--nodejs)
- [Provider Comparison and Limits](#provider-comparison-and-limits)
- [Python Speech-to-Text Guide (`provider.audio`)](#python-speech-to-text-guide-provideraudio)
  - [Quick Start (`transcribe()` on Files & Bytes — Async & Sync)](#quick-start-transcribe-on-files--bytes--async--sync)
  - [Live Chunk Streaming & Interactive Sessions (`transcribe_stream` & `session`)](#live-chunk-streaming--interactive-sessions-transcribe_stream--session)
  - [Local Inspection & Validation (`inspect`, `validate`)](#local-inspection--validation-inspect-validate)
  - [Provider-Specific Options](#provider-specific-options)
  - [Audio Errors & Cancellation](#audio-errors--cancellation)

---

## Inspecting Provider Audio Limits (`C` → `Python` → `Rust` → `Node.js`)

Query the active client's supported audio formats, sample rate, byte limits, and duration limits at runtime:

### 1. C (`C99 ABI`)

```c
wp_owned_str_t limits_json = {0};
if (wp_audio_limits(client, &limits_json, &err) == WP_OK) {
    printf("Audio limits: %.*s\n", (int)limits_json.len, limits_json.data);
    wp_owned_str_free(&limits_json);
}
```

Native audio session opening & cleanup are defined via `wp_audio_open_stream` and `wp_audio_stream_destroy` (`include/webaiprovider/webaiprovider.h`), built over `wp_ws_*` (`include/webaiprovider/transport.h`).

### 2. Python (`webai-provider`)

```python
limits = provider.audio.limits  # AudioLimits dataclass
print(limits.formats, limits.default_sample_rate, limits.max_duration_seconds, limits.max_bytes)
```

### 3. Rust (`webaiprovider`)

```rust
let limits_json = client.audio().limits()?;
// Or async (`AsyncClient`):
// let limits_json = async_client.audio().limits().await?;
println!("Audio limits JSON: {limits_json}");
```

### 4. Node.js (`webaiprovider`)

```js
const limitsJson = await client.audio.limits();
console.log("Audio limits:", JSON.parse(limitsJson));
```

[Back to top](#contents)

---

## Provider Comparison and Limits

| Provider | Transport | Supported Formats | Default Rate & Client Limits | Language & Context |
| --- | --- | --- | --- | --- |
| **ChatGPT** | WebSocket | `pcm16`, `wav` | `16000 Hz` · `300 s` / `4 MiB` *(30 s/utterance)* | Hint: Yes · Context: Yes |
| **Claude** | WebSocket | `pcm16`, `wav`, `opus` | `16000 Hz` · `600 s` | Hint: Yes · Context: Yes |
| **Gemini** | WebChannel + S3 | `pcm16`, `wav`, `webm_opus`, `ogg_vorbis`, `mp4_aac` | `16000 Hz` *(auto-resampled)* · `210 s` / `30 s` silence | Hint: Yes *(ZH mapped)* · Context: No |
| **Grok** | WebSocket | `pcm16`, `wav` | `16000 Hz` · No client duration/size cap | Auto-detected · Context: No |

### Endpoints & Account Notes

- **Endpoints:**
  - ChatGPT: `wss://chatgpt.com/backend-api/dictation/stream` *(or `v2/stream`)*
  - Claude: `wss://claude.ai/api/ws/speech_to_text/voice_stream`
  - Gemini: `speechs3proto2-pa.clients6.google.com/s3web/prod/streaming/channel`
  - Grok: `wss://grok.com/ws/v1/stt`
- **Quota Enforcement:** Server-side rate limiting, concurrent stream caps, and overall dictation quotas depend on your web account tier (`RateLimited` is raised when throttled).
- **Claude `4421` Fallback:** If Claude refuses the initial `speech_backend=claudeai-speech` dial (`4421`), `ClaudeAudio` / `AsyncClaudeAudio` automatically redials once without `speech_backend` and replays buffered audio (up to 640 KB).
- **Gemini Auth & Live Word Partials:** Automatically reads `SAPISID` cookies (`SAPISIDHASH`) plus `VVlN6d` (`X-Goog-Api-Key`) and `QrtxK` (`X-Goog-AuthUser`) extracted during bootstrap. Live streaming uses the `intelligent-dictation` S3 service with `field 41 = 1` and background chunk coalescing (`~240 ms` / `8 KiB`) for smooth word-by-word `partial` events in real time.

[Back to top](#contents)

---

## Python Speech-to-Text Guide (`provider.audio`)

### Quick Start (`transcribe()` on Files & Bytes — Async & Sync)

**Asynchronous (`AsyncWebAIProvider`):**

```python
import asyncio
from pathlib import Path
from webaiprovider import AsyncClaudeWebAIProvider, WebAIAccount, WebAIProviderType


async def main() -> None:
    account = WebAIAccount.from_browser(WebAIProviderType.CLAUDE)
    async with AsyncClaudeWebAIProvider(account) as provider:
        result = await provider.audio.transcribe(Path("voice-note.wav"), language="en")
        print(result.text)


asyncio.run(main())
```

**Synchronous (`WebAIProvider`):**

```python
from pathlib import Path
from webaiprovider import ChatGPTWebAIProvider, WebAIAccount, WebAIProviderType

account = WebAIAccount.from_browser(WebAIProviderType.CHATGPT)
with ChatGPTWebAIProvider(account) as provider:
    result = provider.audio.transcribe(Path("voice-note.wav"), language="tr")
    print(result.text)
```

For WAV inputs, sample rate, channel count, and duration are read directly from the RIFF header. Multi-channel PCM/WAV audio is downmixed to mono automatically; Gemini also auto-resamples WAV/PCM16 inputs to 16 kHz mono WAV before uploading.

### Live Chunk Streaming & Interactive Sessions (`transcribe_stream` & `session`)

- **`transcribe_stream(chunks, ...)`** yields incremental `TranscriptionEvent` objects (`session_started`, `speech_started`, `partial`, `final`, `speech_stopped`, `done`, `warning`) as partial or finalized text arrives:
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
- **`session(...)`** gives interactive push-to-talk control (`send(chunk)`, `finish() -> TranscriptionResult`, `cancel()`):
  ```python
  async with provider.audio.session(format="pcm16", sample_rate=16000, language="en") as sess:
      await sess.send(pcm_chunk_1)
      await sess.send(pcm_chunk_2)
      result = await sess.finish()
      print(result.text)
  ```
  Leaving `with` / `async with` before calling `finish()` automatically calls `cancel()`, closing the stream without blocking for server drain.

### Local Inspection & Validation (`inspect`, `validate`)

```python
info = provider.audio.inspect(Path("recording.wav"))
validated = provider.audio.validate(Path("recording.wav"))
```

- `inspect(audio, *, format=None, sample_rate=None, channels=None) -> AudioInfo`: Detects magic bytes (`WAV`, `WEBM_OPUS`, `OGG_VORBIS`, `OPUS`, `MP4_AAC`, `PCM16`), parses WAV headers, and computes `duration_seconds`.
- `validate(...) -> AudioInfo`: Enforces `provider.audio.limits` (`formats`, `max_bytes`, `max_duration_seconds`) and raises `AudioValidationError` on invalid, empty, unaligned, corrupt, or oversized inputs.

### Provider-Specific Options

Accessing `provider.audio` on concrete classes (`ChatGPTWebAIProvider`, `ClaudeWebAIProvider`, `GeminiWebAIProvider`, `GrokWebAIProvider`, and `Async*`) exposes provider-specific keyword arguments:

- **ChatGPT (`ChatGPTAudio` / `AsyncChatGPTAudio`):** `conversation_id`, `parent_message_id`, `vad_threshold=0.5`, `prefix_padding_ms=300`, `silence_duration_ms=500`, `transcript_delivery_mode="segment"` (`"segment"` | `"final_only"`), `use_v2_stream=False`.
- **Claude (`ClaudeAudio` / `AsyncClaudeAudio`):** `endpointing_ms=300`, `utterance_end_ms=1000`, `stt_provider="deepgram-nova3"`, `conversation_id`, `organization_uuid`, `use_conversation_engine=True`.
- **Gemini (`GeminiAudio` / `AsyncGeminiAudio`):** `locale=None`, `silence_timeout_seconds=30.0`, `auth_user=None` *(defaults to `QrtxK`)*.
- **Grok (`GrokAudio` / `AsyncGrokAudio`):** `model="grok-voice-transcribe-2.0"` *(also `"grok-stt-2-fast"`)*, `endpointing_ms=400`, `vad_threshold=0.5`, `interim_results=True`.

### Audio Errors & Cancellation

| Exception | When Raised |
| --- | --- |
| `AudioValidationError` *(subclass of `ContentError`)* | Empty audio, corrupt WAV, odd/unaligned PCM16 bytes, unsupported container/format, invalid option, or exceeded `max_bytes` / `max_duration_seconds`. |
| `TranscriptionError` *(subclass of `WebAIProviderError`)* | Remote STT error frames (`session.error`, `transcript.failed`, `TranscriptError`, Gemini S3 status `2`) or unexpected protocol failure. Carries `.provider`, `.code`, and `.fatal`. |
| `AccountPaused` | Missing/expired cookies, missing ChatGPT `accessToken`, or HTTP `401`/`403`. |
| `RateLimited` | Remote dictation quota or concurrency throttling (`429`). |
| `FeatureUnavailable` | Provider lacks `Capability.TRANSCRIBE`. |

[Back to top](#contents)

---

[← Previous: 06 · Tools and Deep Research](tools-and-deep-research.md) · **Next:** [08 · Quick API Reference →](api-reference.md)
