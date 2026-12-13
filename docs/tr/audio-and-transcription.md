[← Önceki: 06 · Araçlar ve Derin Araştırma](tools-and-deep-research.md) · [Belge Haritası](README.md) · [Sonraki: 08 · Hızlı API Başvuru Kartı →](api-reference.md)

# 07 · Ses ve Konuşmayı Metne Çevirme (`provider.audio`)

> **v2.3.0 ile eklendi:** ChatGPT, Claude, Gemini ve Grok için ek bağımlılıksız konuşmayı metne çevirme (`Capability.TRANSCRIBE` ve `provider.audio`) API'leri `v2.3.0` sürümünde eklendi.

Mevcut web oturumlarınızı kullanarak **ChatGPT**, **Claude**, **Gemini** ve **Grok** üzerinde kayıtlı sesleri (`bytes`, `Path` veya ikili dosya akışları) ve canlı ses parçacıklarını ek bağımlılık gerektirmeden metne dönüştürün.

> **Kapsam notu:** Konuşmayı metne çevirme (`provider.audio`), her sağlayıcının web istemcisindeki dikte/STT uç noktalarını kullanır. Kullanım kotası, eşzamanlı oturum sınırı ve erişilebilirlik web hesabınıza ve abonelik düzeyinize bağlıdır. Mikrofon yakalama kasıtlı olarak kütüphane dışındadır (PortAudio gibi yerel C bağımlılıkları eklenmez); uygulamanızdaki mikrofon veya ses kaynağından gelen PCM16/WAV parçalarını doğrudan aktarabilirsiniz.

---

## Konu Dizini

- [Hızlı Başlangıç (Dosya veya Bayt)](#hızlı-başlangıç-dosya-veya-bayt)
- [Canlı Parça Akışı ve Etkileşimli Oturumlar](#canlı-parça-akışı-ve-etkileşimli-oturumlar)
- [Yerel İnceleme, Doğrulama ve Sınırlar](#yerel-inceleme-doğrulama-ve-sınırlar)
- [Sağlayıcı Karşılaştırması ve Limitler](#sağlayıcı-karşılaştırması-ve-limitler)
- [Sağlayıcıya Özel Seçenekler](#sağlayıcıya-özel-seçenekler)
- [Hata Yönetimi ve İptal](#hata-yönetimi-ve-iptal)

---

## Hızlı Başlangıç (Dosya veya Bayt)

### Asenkron (`AsyncWebAIProvider`)

```python
import asyncio
from pathlib import Path

from webaiprovider import AsyncClaudeWebAIProvider, WebAIAccount, WebAIProviderType


async def main() -> None:
    account = WebAIAccount.from_browser(WebAIProviderType.CLAUDE)
    async with AsyncClaudeWebAIProvider(account) as provider:
        result = await provider.audio.transcribe(
            Path("ses-kaydi.wav"),
            language="tr",
        )
        print(result.text)


asyncio.run(main())
```

### Senkron (`WebAIProvider`)

```python
from pathlib import Path

from webaiprovider import ChatGPTWebAIProvider, WebAIAccount, WebAIProviderType

account = WebAIAccount.from_browser(WebAIProviderType.CHATGPT)
with ChatGPTWebAIProvider(account) as provider:
    result = provider.audio.transcribe(Path("ses-kaydi.wav"), language="tr")
    print(result.text)
```

WAV dosyalarında örnekleme hızı (`sample_rate`), kanal sayısı ve süre RIFF başlığından otomatik okunur. Çok kanallı PCM/WAV sesler otomatik olarak monoya indirilir; Gemini ek olarak PCM16/WAV girdilerini göndermeden önce otomatik olarak 16 kHz mono WAV formatına örnekler.

[Yukarı dön](#konu-dizini)

---

## Canlı Parça Akışı ve Etkileşimli Oturumlar

### `transcribe_stream(chunks, ...)`

Sağlayıcıdan geçici (`partial`) veya kesinleşmiş (`final`) metin geldikçe artımlı `TranscriptionEvent` olayları üretir (`session_started`, `speech_started`, `partial`, `final`, `speech_stopped`, `done`, `warning`):

```python
async for event in provider.audio.transcribe_stream(
    mikrofon_pcm16_parcalari(),
    format="pcm16",
    sample_rate=16000,
    language="tr",
):
    if event.type in ("partial", "final"):
        print(event.text)
```

### `session(...)`

Arayüzünüz mikrofon başlatma, parça gönderme (`send`), bitirip sonucu alma (`finish`) veya anında iptal (`cancel`) akışını yönettiğinde `provider.audio.session(...)` kullanın:

```python
async with provider.audio.session(format="pcm16", sample_rate=16000, language="tr") as sess:
    await sess.send(pcm_parca_1)
    await sess.send(pcm_parca_2)
    result = await sess.finish()
    print(result.text)
```

`finish()` çağrılmadan `with` / `async with` bloğundan çıkıldığında otomatik olarak `cancel()` çalıştırılır ve bağlantı beklemeden kapatılır.

[Yukarı dön](#konu-dizini)

---

## Yerel İnceleme, Doğrulama ve Sınırlar

Ağ bağlantısı açmadan önce yerel ses dosyasını inceleyebilir ve sağlayıcı limitlerine göre doğrulayabilirsiniz:

```python
limits = provider.audio.limits
info = provider.audio.inspect(Path("kayit.wav"))
validated = provider.audio.validate(Path("kayit.wav"))
```

- `inspect(audio, *, format=None, sample_rate=None, channels=None) -> AudioInfo`: sihirli baytları (`WAV`, `WEBM_OPUS`, `OGG_VORBIS`, `OPUS`, `MP4_AAC`, `PCM16`) tanır, WAV başlığını okur ve `duration_seconds` hesaplar.
- `validate(...) -> AudioInfo`: `provider.audio.limits` (desteklenen biçimler, `max_bytes`, `max_duration_seconds`) kurallarını denetler; uygunsuz, boş veya sınırı aşan seslerde `AudioValidationError` yükseltir.

[Yukarı dön](#konu-dizini)

---

## Sağlayıcı Karşılaştırması ve Limitler

Dört sağlayıcı da `Capability.TRANSCRIBE` yeteneğini ve ortak `provider.audio` arayüzünü sunar:

| Sağlayıcı | Taşıma | Desteklenen Biçimler | Varsayılan Hız ve İstemci Limitleri | Dil ve Bağlam |
| --- | --- | --- | --- | --- |
| **ChatGPT** | WebSocket | `pcm16`, `wav` | `16000 Hz` · `300 sn` / `4 MiB` *(ifade başı 30 sn)* | Dil ipucu: Evet · Bağlam: Evet |
| **Claude** | WebSocket | `pcm16`, `wav`, `opus` | `16000 Hz` · `600 sn` | Dil ipucu: Evet · Bağlam: Evet |
| **Gemini** | WebChannel + S3 | `pcm16`, `wav`, `webm_opus`, `ogg_vorbis`, `mp4_aac` | `16000 Hz` *(otomatik yeniden örnekleme)* · `210 sn` / `30 sn` sessizlik | Dil ipucu: Evet *(ZH eşlenir)* · Bağlam: Hayır |
| **Grok** | WebSocket | `pcm16`, `wav` | `16000 Hz` · İstemci süre/boyut sınırı yok | Otomatik algılama *(ipucu yok sayılır)* · Bağlam: Hayır |

### Uç Noktalar ve Hesap Notları

- **Uç noktalar:** ChatGPT (`wss://chatgpt.com/backend-api/dictation/stream`), Claude (`wss://claude.ai/api/ws/speech_to_text/voice_stream`), Gemini (`speechs3proto2-pa.clients6.google.com/s3web/prod/streaming/channel`), Grok (`wss://grok.com/ws/v1/stt`).

- **ChatGPT, Claude, Gemini, Grok:** Dakika başına kullanım sıklığı, eşzamanlı akış ve genel konuşma kotası sunucu tarafında web aboneliğinize göre belirlenir; sınır aşıldığında `RateLimited` hatası fırlatılır.
- **Claude `4421` Yedek Bağlantısı:** Claude ilk `speech_backend=claudeai-speech` bağlantısını `4421` koduyla reddederse, `ClaudeAudio` / `AsyncClaudeAudio` `speech_backend` olmadan bir kez otomatik yeniden bağlanır ve önbelleğe alınan ilk ses parçalarını (640 KB'a kadar) tekrar gönderir.
- **Gemini Kimlik Doğrulama ve Canlı Akış:** Gemini önyükleme HTML'inden alınan `VVlN6d` (`X-Goog-Api-Key`), `QrtxK` (`X-Goog-AuthUser`) alanları ve `SAPISID` çerezlerinden (`SAPISIDHASH`) yararlanır. `v2.3.1` itibarıyla canlı akış, kelime kelime anlık `partial` olayları için `intelligent-dictation` S3 servisini, `field 41 = 1` bayrağını ve arka plan parça birleştirmeyi (`~240 ms` / `8 KiB`) kullanır.

[Yukarı dön](#konu-dizini)

---

## Sağlayıcıya Özel Seçenekler

Somut sağlayıcı sınıflarındaki (`ChatGPTWebAIProvider`, `ClaudeWebAIProvider`, `GeminiWebAIProvider`, `GrokWebAIProvider` ve `Async*` karşılıkları) `provider.audio` üzerinden sağlayıcıya özgü seçenekler tipli olarak kullanılabilir:

- **ChatGPT (`ChatGPTAudio` / `AsyncChatGPTAudio`):**
  - `conversation_id: str | None`, `parent_message_id: str | None`
  - `vad_threshold: float = 0.5`, `prefix_padding_ms: int = 300`, `silence_duration_ms: int = 500`
  - `transcript_delivery_mode: Literal["segment", "final_only"] = "segment"`
  - `use_v2_stream: bool = False` *(`/backend-api/dictation/v2/stream` uç noktası)*
- **Claude (`ClaudeAudio` / `AsyncClaudeAudio`):**
  - `endpointing_ms: int = 300`, `utterance_end_ms: int = 1000`
  - `stt_provider: str = "deepgram-nova3"`
  - `conversation_id: str | None`, `organization_uuid: str | None`
  - `use_conversation_engine: bool = True`
- **Gemini (`GeminiAudio` / `AsyncGeminiAudio`):**
  - `locale: str | None = None`
  - `silence_timeout_seconds: float = 30.0`
  - `auth_user: str | None = None` *(varsayılan olarak `WIZ_global_data` içindeki `QrtxK` kullanılır)*
- **Grok (`GrokAudio` / `AsyncGrokAudio`):**
  - `model: str = "grok-voice-transcribe-2.0"` *(`"grok-stt-2-fast"` desteklenir)*
  - `endpointing_ms: int = 400`, `vad_threshold: float = 0.5`, `interim_results: bool = True`

[Yukarı dön](#konu-dizini)

---

## Hata Yönetimi ve İptal

| İstisna | Ne Zaman Yükseltilir |
| --- | --- |
| `AudioValidationError` *(`ContentError` alt sınıfı)* | Boş girdi, bozuk WAV, hizasız PCM16 baytı, desteklenmeyen biçim, geçersiz parametre veya `max_bytes` / `max_duration_seconds` aşımı. |
| `TranscriptionError` *(`WebAIProviderError` alt sınıfı)* | Sunucu STT/dikte hata karesi (`session.error`, `transcript.failed`, `TranscriptError`, Gemini S3 durum `2`) veya beklenmeyen protokol/transport hatası. `.provider`, `.code` ve `.fatal` alanlarını taşır. |
| `AccountPaused` | Eksik/süresi dolmuş oturum çerezi, eksik ChatGPT `accessToken` veya HTTP `401`/`403` reddi. |
| `RateLimited` | Sunucu kotası, hız sınırı veya eşzamanlılık kısıtı (`429` / hız sınırı kodları). |
| `FeatureUnavailable` | Sağlayıcı `Capability.TRANSCRIBE` desteklemiyorsa. |

[Yukarı dön](#konu-dizini)

---

[← Önceki: 06 · Araçlar ve Derin Araştırma](tools-and-deep-research.md) · [Belge Haritası](README.md) · **Sonraki:** [08 · Hızlı API Başvuru Kartı →](api-reference.md)
