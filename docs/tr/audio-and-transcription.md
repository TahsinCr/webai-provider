[← Önceki: 06 · Araçlar ve Derin Araştırma](tools-and-deep-research.md) · [Belge Haritası](README.md) · [Sonraki: 08 · Çok Dilli API Başvuru Kartı →](api-reference.md)

# 07 · Ses ve Konuşmayı Metne Çevirme (`audio.limits`, `wp_audio_*`, `provider.audio`)

Kayıtlı ses dosyalarını (`bytes`, `Path`, ikili akışlar) ve canlı mikrofon parçalarını **ChatGPT**, **Claude**, **Gemini** ve **Grok** web oturumların üzerinden — sıfır ek PortAudio bağımlılığıyla — yazıya dök.

> Dört dilin tamamı (`C99`, `Python`, `Rust`, `Node.js`), `src/audio/` içindeki yerel motorlar sayesinde ses limitlerini (`audio.limits`), toplu çözümü (`transcribe`), canlı akışı (`transcribe_stream`) ve çift yönlü etkileşimli ses oturumlarını (`open_stream` / `AudioStream`) tam olarak destekler. Kotalar hesabına bağlıdır.

---

## Konu Dizini

- [Sağlayıcı Ses Limitlerini Sorgulama (`C` → `Python` → `Rust` → `Node.js`)](#sağlayıcı-ses-limitlerini-sorgulama-c--python--rust--nodejs)
- [Diller Arası Konuşmadan Metne Çevirme (`C` → `Python` → `Rust` → `Node.js`)](#diller-arası-konuşmadan-metne-çevirme-c--python--rust--nodejs)
- [Sağlayıcı Karşılaştırması ve Limitler](#sağlayıcı-karşılaştırması-ve-limitler)
- [Python Konuşmayı Metne Çevirme Rehberi (`provider.audio`)](#python-konuşmayı-metne-çevirme-rehberi-provideraudio)
  - [Hızlı Başlangıç (`transcribe()` — Asenkron ve Senkron)](#hızlı-başlangıç-transcribe--asenkron-ve-senkron)
  - [Canlı Parça Akışı ve Etkileşimli Oturumlar (`transcribe_stream` ve `session`)](#canlı-parça-akışı-ve-etkileşimli-oturumlar-transcribe_stream-ve-session)
  - [Yerel İnceleme ve Doğrulama (`inspect`, `validate`)](#yerel-inceleme-ve-doğrulama-inspect-validate)
  - [Sağlayıcıya Özel Seçenekler](#sağlayıcıya-özel-seçenekler)
  - [Ses Hataları ve İptal](#ses-hataları-ve-iptal)

---

## Sağlayıcı Ses Limitlerini Sorgulama (`C` → `Python` → `Rust` → `Node.js`)

### 1. C (`C99 ABI`)

```c
wp_owned_str_t limits_json = {0};
if (wp_audio_limits(client, &limits_json, &err) == WP_OK) {
    printf("Ses limitleri: %.*s\n", (int)limits_json.len, limits_json.data);
    wp_owned_str_free(&limits_json);
}
```

### 2. Python (`webai-provider`)

```python
limits = provider.audio.limits  # AudioLimits veri sınıfı
print(limits.formats, limits.default_sample_rate, limits.max_duration_seconds, limits.max_bytes)
```

### 3. Rust (`webai-provider`)

```rust
let limits = client.audio().limits_info()?;
// Veya asenkron (`AsyncClient`):
// let limits = async_client.audio().limits_info().await?;
println!("Biçimler: {:?}, varsayılan hız: {}", limits.supported_formats, limits.default_sample_rate);
```

### 4. Node.js (`webai-provider`)

```js
const limits = await provider.audio.limits();
console.log(limits.provider, limits.defaultSampleRate, limits.supportedFormats);
```

[Yukarı dön](#konu-dizini)

---

## Diller Arası Konuşmadan Metne Çevirme (`C` → `Python` → `Rust` → `Node.js`)

### 1. C (`C99 ABI`)

```c
wp_audio_config_t cfg = {
    .format = WP_AUDIO_WAV,
    .sample_rate_hz = 16000,
    .channels = 1,
    .bits_per_sample = 16,
    .language_hint = WP_STR_LIT("tr"),
};

wp_owned_str_t result_json = {0};
if (wp_audio_transcribe(client, wav_bytes, wav_len, &cfg, cancel_tok, &result_json, &err) == WP_OK) {
    printf("Metin: %.*s\n", (int)result_json.len, result_json.data);
    wp_owned_str_free(&result_json);
}

/* Canlı etkileşimli ses akışı: */
wp_audio_stream_t *stream = NULL;
wp_audio_open_stream(client, &cfg, on_audio_event, NULL, cancel_tok, &stream, &err);
wp_audio_stream_push(stream, pcm_chunk, pcm_chunk_len, &err);
wp_audio_stream_finish(stream, &result_json, &err);
wp_audio_stream_destroy(stream);
```

### 2. Python (`webai-provider`)

```python
result = await provider.audio.transcribe(Path("ses-notu.wav"), language="tr")
print(result.text)
```

### 3. Rust (`webai-provider`)

```rust
use webaiprovider::{AudioConfig, AudioFormat};

let cfg = AudioConfig { format: AudioFormat::Wav, ..Default::default() };
let result = client.audio().transcribe(&wav_bytes, &cfg, None)?;
println!("Metin: {}", result.text);

// Veya asenkron AsyncAudioStream:
let mut stream = async_client.audio().open_stream(&cfg, None).await?;
stream.push(&pcm_chunk).await?;
let final_res = stream.finish().await?;
```

### 4. Node.js (`webai-provider`)

```ts
import { AudioFormat } from "webai-provider";

const res = await provider.audio.transcribe(wavBytes, { format: AudioFormat.Wav, languageHint: "tr" });
console.log(res.text);

await using live = await provider.audio.openStream({ format: AudioFormat.Pcm16 });
await live.push(pcmChunk);
const done = await live.finish();
```

[Yukarı dön](#konu-dizini)

---

## Sağlayıcı Karşılaştırması ve Limitler

| Sağlayıcı | Aktarım | Örnekleme Hızı | Varsayılan Sınır |
| --- | --- | --- | --- |
| **ChatGPT** | WebSocket | `16000 Hz` | `300 sn` / `4 MiB` |
| **Claude** | WebSocket | `16000 Hz` | `600 sn` |
| **Gemini** | WebChannel + S3 | `16000 Hz` *(oto)* | `210 sn` / `30 sn` sessizlik |
| **Grok** | WebSocket | `16000 Hz` | İstemci sınırı yok |

#### Biçim, Dil ve Sınır Ayrıntıları

- **ChatGPT:** `pcm16` ve `wav` destekler; `300 sn / 4 MiB` sınırı içinde ifade başına `30 sn`; dil ipucu ve bağlam istemini destekler.
- **Claude:** `pcm16`, `wav` ve `opus` destekler; `600 sn` sınırı; dil ipucu ve bağlam istemini destekler.
- **Gemini:** `pcm16`, `wav`, `webm_opus`, `ogg_vorbis`, `mp4_aac` destekler; WAV/PCM16 girdilerini otomatik olarak 16 kHz’e yeniden örnekler; `210 sn` toplam ve `30 sn` sessizlik sınırı; dil ipucunu (`ZH` yerel ayarıyla) destekler, bağlam istemi yoktur.
- **Grok:** `pcm16` ve `wav` destekler; istemci tarafında süre veya boyut sınırı yoktur; dili otomatik algılar, bağlam istemi yoktur.

### Uç Noktalar ve Hesap Notları

- **Uç Noktalar:** ChatGPT (`wss://chatgpt.com/backend-api/dictation/stream` veya `v2/stream`), Claude (`wss://claude.ai/api/ws/speech_to_text/voice_stream`), Gemini (`speechs3proto2-pa.clients6.google.com/s3web/prod/streaming/channel`), Grok (`wss://grok.com/ws/v1/stt`).
- **Kota ve Sınırlar:** Sunucu hız sınırları, eşzamanlı akış limiti ve günlük dikte kotaları web hesabının düzeyine göre sunucu tarafından belirlenir (kısıtlamada `RateLimited` yükselir).
- **Claude `4421` Yedeği:** Claude ilk `speech_backend=claudeai-speech` bağlantısını `4421` koduyla kapatırsa `ClaudeAudio` / `AsyncClaudeAudio` `speech_backend` olmadan bir kez daha bağlanır ve önbelleğe aldığı sesi (640 KB’a kadar) yeniden gönderir.
- **Gemini Canlı Kelime Parçaları:** `SAPISIDHASH` (`SAPISID`) + `VVlN6d` (`X-Goog-Api-Key`) + `QrtxK` (`X-Goog-AuthUser`) bilgilerini otomatik çeker; `intelligent-dictation` S3 servisi ve arka plan parça birleştirme (`~240 ms` / `8 KiB`) ile kelime kelime anlık `partial` akışı üretir.

[Yukarı dön](#konu-dizini)

---

## Python Konuşmayı Metne Çevirme Rehberi (`provider.audio`)

### Hızlı Başlangıç (`transcribe()` — Asenkron ve Senkron)

```python
import asyncio
from pathlib import Path
from webaiprovider import AsyncClaudeWebAIProvider, WebAIAccount, WebAIProviderType


async def main() -> None:
    account = WebAIAccount.from_browser(WebAIProviderType.CLAUDE)
    async with AsyncClaudeWebAIProvider(account) as provider:
        result = await provider.audio.transcribe(Path("ses-notu.wav"), language="en")
        print(result.text)


asyncio.run(main())
```

Senkron kullanımda:

```python
from pathlib import Path
from webaiprovider import ChatGPTWebAIProvider, WebAIAccount, WebAIProviderType

account = WebAIAccount.from_browser(WebAIProviderType.CHATGPT)
with ChatGPTWebAIProvider(account) as provider:
    result = provider.audio.transcribe(Path("ses-notu.wav"), language="tr")
    print(result.text)
```

WAV girdilerinde örnekleme hızı, kanal sayısı ve süre RIFF başlığından okunur; çok kanallı PCM/WAV otomatik monoya indirgenir ve Gemini yüklemeden önce 16 kHz mono WAV biçimine dönüştürür.

### Canlı Parça Akışı ve Etkileşimli Oturumlar (`transcribe_stream` ve `session`)

- `transcribe_stream(chunks, ...)` kısmi ve kesin metinleri `TranscriptionEvent` olarak anında akıtır (`session_started`, `speech_started`, `partial`, `final`, `speech_stopped`, `done`, `warning`).
- `session(...)` bas-konuş (push-to-talk) arayüzleri için `send(chunk)`, `finish()` ve `cancel()` kontrolü verir (`finish()` çağrılmadan bloktan çıkılırsa `cancel()` otomatik tetiklenir):

```python
async with provider.audio.session(format="pcm16", sample_rate=16000, language="en") as sess:
    await sess.send(pcm_chunk_1)
    await sess.send(pcm_chunk_2)
    result = await sess.finish()
    print(result.text)
```

### Yerel İnceleme ve Doğrulama (`inspect`, `validate`)

- `provider.audio.inspect(Path("recording.wav")) -> AudioInfo`: Sihirli baytları (`WAV`, `WEBM_OPUS`, `OGG_VORBIS`, `OPUS`, `MP4_AAC`, `PCM16`), WAV başlığını ve süreyi ağ bağlantısı açmadan çözümler.
- `provider.audio.validate(...) -> AudioInfo`: `provider.audio.limits` kurallarını denetler; uygunsuz durumda `AudioValidationError` yükseltir.

### Sağlayıcıya Özel Seçenekler

- **ChatGPT (`ChatGPTAudio` / `AsyncChatGPTAudio`):** `conversation_id`, `parent_message_id`, `vad_threshold=0.5`, `prefix_padding_ms=300`, `silence_duration_ms=500`, `transcript_delivery_mode="segment"`, `use_v2_stream=False`.
- **Claude (`ClaudeAudio` / `AsyncClaudeAudio`):** `endpointing_ms=300`, `utterance_end_ms=1000`, `stt_provider="deepgram-nova3"`, `conversation_id`, `organization_uuid`, `use_conversation_engine=True`.
- **Gemini (`GeminiAudio` / `AsyncGeminiAudio`):** `locale=None`, `silence_timeout_seconds=30.0`, `auth_user=None` *(varsayılan `QrtxK`)*.
- **Grok (`GrokAudio` / `AsyncGrokAudio`):** `model="grok-voice-transcribe-2.0"` *(veya `"grok-stt-2-fast"`)*, `endpointing_ms=400`, `vad_threshold=0.5`, `interim_results=True`.

### Ses Hataları ve İptal

| İstisna | Üst Sınıf | Özet |
| --- | --- | --- |
| `AudioValidationError` | `ContentError` | Geçersiz yerel ses girdisi veya seçeneği |
| `TranscriptionError` | `WebAIProviderError` | Uzak STT hata çerçevesi veya protokol hatası |
| `AccountPaused` | `WebAIProviderError` | Eksik/geçersiz kimlik doğrulaması (`401`/`403`) |
| `RateLimited` | `WebAIProviderError` | Dikte kotası veya eşzamanlılık sınırı (`429`) |
| `FeatureUnavailable` | `WebAIProviderError` | Sağlayıcıda `Capability.TRANSCRIBE` yok |

#### Ses Hata Ayrıntıları

- **`AudioValidationError`:** Boş girdi, bozuk WAV başlığı, hizasız PCM16 baytları, desteklenmeyen biçim, geçersiz seçenek veya aşılan `max_bytes` / `max_duration_seconds` değerinde yükselir.
- **`TranscriptionError`:** Uzak STT hata çerçevesi (`session.error`, `transcript.failed`, `TranscriptError`, Gemini S3 status `2`) veya beklenmeyen protokol hatasında yükselir; `.provider`, `.code` ve `.fatal` alanlarını taşır.
- **`AccountPaused`:** Eksik/süresi dolmuş çerezler, eksik ChatGPT `accessToken` veya HTTP `401`/`403` durumlarında yükselir.
- **`RateLimited` / `FeatureUnavailable`:** Dikte kotası/eşzamanlılık sınırı (`429`) aşıldığında veya sağlayıcı `Capability.TRANSCRIBE` desteklemediğinde yükselir.

[Yukarı dön](#konu-dizini)

---

[← Önceki: 06 · Araçlar ve Derin Araştırma](tools-and-deep-research.md) · **Sonraki:** [08 · Çok Dilli API Başvuru Kartı →](api-reference.md)
