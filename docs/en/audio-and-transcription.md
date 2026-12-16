[← Previous: 06 · Tools and Deep Research](tools-and-deep-research.md) · [Documentation Map](README.md) · [Next: 08 · Quick API Reference →](api-reference.md)

# 07 · Audio and Speech-to-Text (`audio.limits`, `wp_audio_*`, `provider.audio`)

Transcribe recorded audio (`bytes`, `Path`, or binary streams) and live microphone chunks across **ChatGPT**, **Claude**, **Gemini**, and **Grok** using your existing web sessions—with zero extra PortAudio/audio runtime dependencies.

> All four SDKs (`C99`, `Python`, `Rust`, `Node.js`) share full native support for querying audio limits (`audio.limits`), batch transcription (`transcribe`), live chunk streaming (`transcribe_stream`), and interactive bi-directional sessions (`open_stream` / `AudioStream`), executed natively inside `src/audio/`. Quotas and availability depend on your account.

---

## Contents

- [Inspecting Provider Audio Limits (`C` → `Python` → `Rust` → `Node.js`)](#inspecting-provider-audio-limits-c--python--rust--nodejs)
- [Speech-to-Text Across Languages (`C` → `Python` → `Rust` → `Node.js`)](#speech-to-text-across-languages-c--python--rust--nodejs)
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

### 2. Python (`webai-provider`)

```python
limits = provider.audio.limits  # AudioLimits dataclass
print(limits.formats, limits.default_sample_rate, limits.max_duration_seconds, limits.max_bytes)
```

### 3. Rust (`webai-provider`)

```rust
let limits = client.audio().limits_info()?;
// Or async (`AsyncClient`):
// let limits = async_client.audio().limits_info().await?;
println!("Formats: {:?}, default rate: {}", limits.supported_formats, limits.default_sample_rate);
```

### 4. Node.js (`webai-provider`)

```js
const limits = await provider.audio.limits();
console.log(limits.provider, limits.defaultSampleRate, limits.supportedFormats);
```

[Back to top](#contents)

---

## Speech-to-Text Across Languages (`C` → `Python` → `Rust` → `Node.js`)

### 1. C (`C99 ABI`)

```c
wp_audio_config_t cfg = {
    .format = WP_AUDIO_WAV,
    .sample_rate_hz = 16000,
    .channels = 1,
    .bits_per_sample = 16,
    .language_hint = WP_STR_LIT("en"),
};

wp_owned_str_t result_json = {0};
if (wp_audio_transcribe(client, wav_bytes, wav_len, &cfg, cancel_tok, &result_json, &err) == WP_OK) {
    printf("Transcript: %.*s\n", (int)result_json.len, result_json.data);
    wp_owned_str_free(&result_json);
}

/* Live interactive streaming: */
wp_audio_stream_t *stream = NULL;
wp_audio_open_stream(client, &cfg, on_audio_event, NULL, cancel_tok, &stream, &err);
wp_audio_stream_push(stream, pcm_chunk, pcm_chunk_len, &err);
wp_audio_stream_finish(stream, &result_json, &err);
wp_audio_stream_destroy(stream);
```

### 2. Python (`webai-provider`)

```python
result = await provider.audio.transcribe(Path("voice-note.wav"), language="en")
print(result.text)
```

### 3. Rust (`webai-provider`)

```rust
use webaiprovider::{AudioConfig, AudioFormat};

let cfg = AudioConfig { format: AudioFormat::Wav, ..Default::default() };
let result = client.audio().transcribe(&wav_bytes, &cfg, None)?;
println!("Transcript: {}", result.text);

// Or interactive AsyncAudioStream:
let mut stream = async_client.audio().open_stream(&cfg, None).await?;
stream.push(&pcm_chunk).await?;
let final_res = stream.finish().await?;
```

### 4. Node.js (`webai-provider`)

```ts
import { AudioFormat, TranscriptionEventKind } from "webai-provider";

const res = await provider.audio.transcribe(wavBytes, { format: AudioFormat.Wav, languageHint: "en" });
console.log(res.text);

await using live = await provider.audio.openStream({ format: AudioFormat.Pcm16 });
await live.push(pcmChunk);
const done = await live.finish();
```

[Back to top](#contents)

---

## Provider Comparison and Limits

| Provider | Transport | Sample Rate | Default Cap |
| --- | --- | --- | --- |
| **ChatGPT** | WebSocket | `16000 Hz` | `300 s` / `4 MiB` |
| **Claude** | WebSocket | `16000 Hz` | `600 s` |
| **Gemini** | WebChannel + S3 | `16000 Hz` *(auto)* | `210 s` / `30 s` silence |
| **Grok** | WebSocket | `16000 Hz` | No client cap |

#### Format, Language & Limit Details

- **ChatGPT:** Supports `pcm16`, `wav`; `30 s` per utterance inside the `300 s / 4 MiB` cap; supports language hint and context prompt.
- **Claude:** Supports `pcm16`, `wav`, `opus`; `600 s` cap; supports language hint and context prompt.
- **Gemini:** Supports `pcm16`, `wav`, `webm_opus`, `ogg_vorbis`, `mp4_aac`; auto-resamples WAV/PCM16 inputs to 16 kHz; `210 s` cap / `30 s` silence timeout; supports language hint (`ZH` locale mapped) without context prompt.
- **Grok:** Supports `pcm16`, `wav`; no client-side duration or size limit; auto-detects language without context prompt.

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

| Exception | Base Class | Summary |
| --- | --- | --- |
| `AudioValidationError` | `ContentError` | Invalid local audio input or option |
| `TranscriptionError` | `WebAIProviderError` | Remote STT error frame or failure |
| `AccountPaused` | `WebAIProviderError` | Missing/expired auth (`401`/`403`) |
| `RateLimited` | `WebAIProviderError` | Dictation quota or concurrency limit (`429`) |
| `FeatureUnavailable` | `WebAIProviderError` | Missing `Capability.TRANSCRIBE` |

#### Audio Error Details

- **`AudioValidationError`:** Raised on empty audio, corrupt WAV headers, odd/unaligned PCM16 bytes, unsupported container/format, invalid option, or exceeded `max_bytes` / `max_duration_seconds`.
- **`TranscriptionError`:** Raised on remote STT error frames (`session.error`, `transcript.failed`, `TranscriptError`, Gemini S3 status `2`) or unexpected protocol failure; carries `.provider`, `.code`, and `.fatal`.
- **`AccountPaused`:** Raised on missing/expired cookies, missing ChatGPT `accessToken`, or HTTP `401`/`403`.
- **`RateLimited` / `FeatureUnavailable`:** Raised when remote dictation quota/concurrency throttles (`429`) or when a provider lacks `Capability.TRANSCRIBE`.

[Back to top](#contents)

---

[← Previous: 06 · Tools and Deep Research](tools-and-deep-research.md) · **Next:** [08 · Quick API Reference →](api-reference.md)
