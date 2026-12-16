[← Önceki: 04 · Sağlayıcı Rehberleri](provider-guides.md) · [Belge Haritası](README.md) · [Sonraki: 06 · Araçlar ve Derin Araştırma →](tools-and-deep-research.md)

# 05 · Hatalar, Transport, Frame Çözücüler, Olaylar ve Performans

Bu bölüm dört dildeki birleşik hata taksonomisini ve güvenli yeniden deneme kurallarını, origin-sınırlı HTTP/WebSocket transport katmanını, artımlı SSE/JSPB çözücüleri, LZ4 & `Retry-After` yardımcılarını, C özel bellek ayırıcılarını (`wp_allocator_t`), Python `EventBus` yapısını ve çevrimdışı yerel benchmark paketini anlatır.

---

## Konu Dizini

- [Hata Taksonomisi ve Güvenli Kurtarma (`C` → `Python` → `Rust` → `Node.js`)](#hata-taksonomisi-ve-güvenli-kurtarma-c--python--rust--nodejs)
  - [Diller Arası Hata Tablosu](#diller-arası-hata-tablosu)
  - [Güvenli Mutasyon ve Hız Sınırı Kurtarma Kuralı](#güvenli-mutasyon-ve-hız-sınırı-kurtarma-kuralı)
- [Origin-Sınırlı HTTP ve WebSocket Transport](#origin-sınırlı-http-ve-websocket-transport)
  - [C99 Yerel Transport, `wp_transport_vtable_t` ve WebSocket (`wp_ws_*`)](#c99-yerel-transport-wp_transport_vtable_t-ve-websocket-wp_ws_)
  - [Python `provider.transport` (`TransportConfig`, `HTTPTransport`, `HttpSession`)](#python-providertransport-transportconfig-httptransport-httpsession)
  - [Rust ve Node.js İstemci Transport Yapılandırması](#rust-ve-nodejs-istemci-transport-yapılandırması)
- [Artımlı Frame Çözücüler (`C` → `Python` → `Rust` → `Node.js`)](#artımlı-frame-çözücüler-c--python--rust--nodejs)
  - [`SseDecoder` (`SSEFrameDecoder`)](#ssedecoder-sseframedecoder)
  - [`JspbDecoder` (`JSPBFrameDecoder`)](#jspbdecoder-jspbframedecoder)
- [Ortak Yardımcılar: LZ4, `Retry-After`, Sentinel ve C Ayırıcıları](#ortak-yardımcılar-lz4-retry-after-sentinel-ve-c-ayırıcıları)
- [Python Olay Veriyolu (`provider.events` — `EventBus` / `AsyncEventBus`)](#python-olay-veriyolu-providerevents--eventbus--asynceventbus)
- [Tanılama ve Yerel Benchmarklar](#tanılama-ve-yerel-benchmarklar)

---

## Hata Taksonomisi ve Güvenli Kurtarma (`C` → `Python` → `Rust` → `Node.js`)

Tüm bağlamalar hataları aynı alan modeline eşler ve `http_status`, `retry_after`, `message_submitted` üç durumlu bilgisi, eksik `capability`, `provider` ve `code` alanlarını taşır:

### Diller Arası Hata Tablosu

| Grup | C99 Aralığı | Temel Sınıf / `ErrorKind` | Kapsam |
| --- | --- | --- | --- |
| **Çekirdek** | `WP_ERR_INVALID_ARG` .. `AMBIGUOUS_MATCH` | `OperationCancelledError` / `Cancelled` | Parametre, durum ve iptal kontrolleri |
| **Ağ / Akış** | `WP_ERR_PROVIDER` .. `COMPATIBILITY` | `WebAIProviderError` / `Provider` | Transport, çözümleme ve gönderim öncesi |
| **Kimlik / Kota** | `WP_ERR_AUTH` .. `PROMPT_TOO_LONG` | `AuthenticationError` / `RateLimited` | Oturum, yetenek ve kota sınırları |
| **İçerik / Ses** | `WP_ERR_CONTENT` .. `TRANSCRIPTION` | `ContentError` / `TranscriptionError` | Yerel doğrulama ve STT hata çerçeveleri |
| **Tarayıcı Eklentisi** | `WP_ERR_PROFILE` .. `INVALID_RESULT` | `ProfileError` / `Profile` | Anahtarlık, DB kilidi, çözme ve CDP |

#### Gruba Göre Hata Varyantları

- **Çekirdek:**
  - *C99 (`wp_status_t`):* `WP_ERR_INVALID_ARG`, `WP_ERR_INVALID_STATE`, `WP_ERR_CONFIGURATION`, `WP_ERR_CANCELLED`, `WP_ERR_UNSUPPORTED_OPERATION`, `WP_ERR_AMBIGUOUS_MATCH`
  - *Python / Node.js:* `OperationCancelledError`, `ConfigurationError`, `UnsupportedOperationError`, `AmbiguousMatchError`
  - *Rust (`ErrorKind`):* `InvalidArg`, `InvalidState`, `Configuration`, `Cancelled`, `UnsupportedOperation`, `AmbiguousMatch`
  - *Ayrıntı:* Yerel parametre veya durum geçişi ihlalleri ile işbirlikli iptal.
- **Ağ / Akış:**
  - *C99:* `WP_ERR_PROVIDER`, `WP_ERR_REQUEST_NOT_SENT`, `WP_ERR_STREAM`, `WP_ERR_FRAME_DECODE`, `WP_ERR_REMOTE_NOT_FOUND`, `WP_ERR_COMPATIBILITY`
  - *Python / Node.js:* `WebAIProviderError`, `RequestNotSentError`, `StreamError`, `FrameDecodeError`, `RemoteNotFound`, `CompatibilityError`
  - *Rust:* `Provider`, `RequestNotSent`, `Stream`, `FrameDecode`, `RemoteNotFound`, `Compatibility`
  - *Ayrıntı:* `RequestNotSent`, isteğin sunucuya hiç ulaşmadığını kesinleştirir (`message_submitted == false`).
- **Kimlik / Kota:**
  - *C99:* `WP_ERR_AUTH`, `WP_ERR_ACCOUNT_PAUSED`, `WP_ERR_FEATURE_UNAVAILABLE`, `WP_ERR_RATE_LIMITED`, `WP_ERR_CHAT_RATE_LIMIT`, `WP_ERR_PROMPT_TOO_LONG`
  - *Python / Node.js:* `AuthenticationError`, `AccountPaused`, `FeatureUnavailable`, `RateLimited`, `ChatRateLimit`, `PromptTooLong`
  - *Rust:* `Authentication`, `AccountPaused`, `FeatureUnavailable`, `RateLimited`, `ChatRateLimit`, `PromptTooLong`
  - *Ayrıntı:* `RateLimited` içinde `retry_after`; `FeatureUnavailable` içinde eksik `capability` taşınır.
- **İçerik / Ses:**
  - *C99:* `WP_ERR_CONTENT`, `WP_ERR_AUDIO_VALIDATION`, `WP_ERR_TRANSCRIPTION`
  - *Python / Node.js:* `ContentError`, `AudioValidationError`, `TranscriptionError`
  - *Rust:* `Content`, `AudioValidation`, `Transcription`
  - *Ayrıntı:* Yerel ses doğrulama hataları veya uzak STT/dikte hata çerçeveleri (`fatal`).
- **Tarayıcı Eklentisi:**
  - *C99:* `WP_ERR_PROFILE` .. `WP_ERR_PROFILE_INVALID_RESULT`
  - *Python / Node.js:* `ProfileError` temel sınıfı ile `ProfileNotFoundError`, `ProfileSessionNotFoundError`, `ProfileDependencyError`, `ProfilePermissionError`, `ProfileDatabaseError`, `ProfileKeyringError`, `ProfileDecryptionError`, `ProfileTimeoutError`, `ProfileInvalidResultError`
  - *Rust:* `Profile`, `ProfileNotFound`, `ProfileSessionNotFound`, `ProfileDependency`, `ProfilePermission`, `ProfileDatabase`, `ProfileKeyring`, `ProfileDecryption`, `ProfileTimeout`, `ProfileInvalidResult`
  - *Ayrıntı:* İşletim sistemi anahtarlığı, SQLite veritabanı kilidi, şifre çözme veya CDP zaman aşımı hataları.

### Güvenli Mutasyon ve Hız Sınırı Kurtarma Kuralı

> **Otomatik mutasyon tekrarı yok:** Ne `libwebaiprovider` ne de `webai-provider`, `HTTP 429` (`RateLimited`) veya `POST` mesaj/proje mutasyonlarında otomatik yeniden deneme yapmaz. Yalnızca idempotent `GET` okumalarında sınırlı ağ hatası tekrarı uygulanır. Mutasyonu yeniden göndermeden önce mutlaka `message_submitted == false` (`WP_TRISTATE_FALSE`) veya `RequestNotSentError` denetimi yapın.

#### 1. C (`C99 ABI`)

```c
wp_error_t err;
wp_error_init(&err);
wp_status_t rc = wp_chats_send_stream(client, &opts, on_event, NULL, &timing, &err);
if (rc == WP_ERR_RATE_LIMITED && err.retry_after_ms >= 0 && err.message_submitted == WP_TRISTATE_FALSE) {
    printf("%" PRId64 " ms sonra güvenle yeniden denenebilir.\n", err.retry_after_ms);
} else if (rc == WP_ERR_REQUEST_NOT_SENT) {
    printf("İstek sunucuya ulaşmadı; güvenle tekrar denenebilir.\n");
} else if (rc == WP_ERR_FEATURE_UNAVAILABLE) {
    printf("Desteklenmeyen yetenek: %s\n", wp_capability_name((wp_capability_t)err.capability));
}
wp_error_reset(&err);
```

#### 2. Python (`webai-provider`)

```python
from webaiprovider import AccountPaused, FeatureUnavailable, RateLimited, RequestNotSentError

try:
    response = chat.ask("Merhaba")
except RateLimited as err:
    if err.retry_after is not None and err.message_submitted is False:
        print(f"{err.retry_after} sn sonra güvenle tekrar denenebilir.")
except RequestNotSentError:
    print("İstek sunucuya ulaşmadı; tekrar denenebilir.")
except AccountPaused:
    print("Oturum yenilenmeli.")
except FeatureUnavailable as err:
    print(f"Desteklenmeyen özellik: {err.capability.value}")
```

#### 3. Rust (`webai-provider`)

```rust
use webaiprovider::ErrorKind;

if let Err(err) = client.chats().send_stream("Merhaba", &opts, |_| true) {
    match err.kind {
        ErrorKind::RateLimited if err.message_submitted == Some(false) => {
            println!("Hız sınırı; bekleme={:?}", err.retry_after);
        }
        ErrorKind::RequestNotSent => println!("Sunucuya ulaşmadı; yeniden denenebilir"),
        ErrorKind::AccountPaused => println!("Yeniden kimlik doğrulama gerekli"),
        ErrorKind::FeatureUnavailable => println!("Eksik yetenek: {:?}", err.capability),
        _ => eprintln!("Hata [{}]: {}", err.code, err.message),
    }
}
```

#### 4. Node.js (`webai-provider`)

```js
import { AccountPaused, FeatureUnavailable, RateLimited, RequestNotSentError } from "webai-provider";

try {
  for await (const ev of client.chats.stream("Merhaba")) { /* ... */ }
} catch (err) {
  if (err instanceof RateLimited && err.retryAfter !== null && err.messageSubmitted === false) {
    console.log(`${err.retryAfter} sn sonra güvenle tekrar denenebilir.`);
  } else if (err instanceof RequestNotSentError) {
    console.log("İstek sunucuya ulaşmadı; tekrar denenebilir.");
  } else if (err instanceof AccountPaused) {
    console.log("Oturum yenilenmeli.");
  } else if (err instanceof FeatureUnavailable) {
    console.log("Eksik yetenek:", err.capability);
  }
}
```

[Yukarı dön](#konu-dizini)

---

## Origin-Sınırlı HTTP ve WebSocket Transport

Doğrudan transport çağrıları sabit origin ile sınırlıdır: yollar `/` ile başlamalıdır; mutlak/protokol-göreli URL’ler (`//`), yol geçişi (`..`, `\`, `#fragment`), farklı `Host` başlığı, özel/loopback IP’ler (açıkça izin verilmedikçe) ve yönlendirmeler reddedilir. DNS çözümlemesi aktarım başına sabitlenerek DNS-rebinding SSRF engellenir.

### C99 Yerel Transport, `wp_transport_vtable_t` ve WebSocket (`wp_ws_*`)

`include/webaiprovider/transport.h` başlığı yerel `libcurl` HTTP ve WebSocket motorlarına doğrudan erişim ile platforma özel yığınlar (iOS `NSURLSession` veya Android Cronet/OkHttp gibi) bağlamak için `wp_transport_vtable_t` arayüzü sunar:

- **HTTP Transport (`wp_transport_t`):** `wp_transport_create`, `wp_transport_destroy`, `wp_transport_origin`, `wp_transport_send`, `wp_transport_stream`, `wp_transport_record_rate_limit` *(bekleme süreleri transport/hesap bazlı izole edilir; bir hesabın hız sınırına takılması diğerlerini etkilemez)*.
- **Yerel WebSocket (`wp_ws_t`):** `wp_ws_connect`, `wp_ws_send` (`wp_ws_frame_flags_t`), `wp_ws_recv`, `wp_ws_close`, `wp_ws_destroy`.

### Python `provider.transport` (`TransportConfig`, `HTTPTransport`, `HttpSession`)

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

- Varsayılan `TransportConfig`: `timeout=(10.0, 50.0)`, `max_response_bytes=64 MiB`, `max_stream_bytes=None` *(sınırsız)*.
- Erken çıkarken `stream()` bağlamını kapat; kalıtılan başlıkları göndermemek için `inherit_headers=False` kullan. Tüm ağ iletişimi ortak yerel `libcurl` motoru üzerinden origin ve DNS-sabitleme denetimleriyle yürür.

### Rust ve Node.js İstemci Transport Yapılandırması

- **Rust (`ClientOptions`):** `origin_override`, `allow_private_ips` (`false`), `verify_tls` (`true`), `connect_timeout_ms`, `read_timeout_ms`, `proxy_url`.
- **Node.js (`new Client(runtime, account, options)`):** `originOverride`, `allowPrivateIps` (`false`), `verifyTls` (`true`), `connectTimeoutMs`, `readTimeoutMs`.

[Yukarı dön](#konu-dizini)

---

## Artımlı Frame Çözücüler (`C` → `Python` → `Rust` → `Node.js`)

Frame çözücüler HTTP katmanından tamamen bağımsızdır ve parçalanmış UTF-8 baytlarını, `CR`/`LF`/`CRLF` sonlarını, çok satırlı `data:` alanlarını ve UTF-16 surrogate-pair JSPB uzunluklarını deterministik işler. Python’daki `SSEFrameDecoder` ve `JSPBFrameDecoder` derlenmişse doğrudan `webaiprovider._core` kullanır.

### `SseDecoder` (`SSEFrameDecoder`)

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
    for frame in decoder.decode(s.iter_bytes()):
        if frame.data == "[DONE]":
            break
        print(frame.event, len(frame.data))
```

#### 3. Rust (`webaiprovider::SseDecoder`)

```rust
use webaiprovider::SseDecoder;

let mut sse = SseDecoder::new()?;
let _ = sse.feed(b"\xEF\xBB\xBFevent: delta\r", false)?;
for frame in sse.feed(b"\ndata: merhaba\n\n", true)? {
    println!("{} -> {}", frame.event, frame.data);
}
```

#### 4. Node.js (`webaiprovider.SseDecoder`)

```js
import { SseDecoder } from "webai-provider";

const sse = new SseDecoder({ maxEventBytes: 2_000_000, maxDataLines: 65_536, strictUtf8: false });
sse.feed(Buffer.from("\ufeffevent: delta\r"), false);
for (const frame of sse.feed(Buffer.from("\ndata: merhaba\n\n"), true)) {
  console.log(frame.event, frame.data);
}
```

### `JspbDecoder` (`JSPBFrameDecoder`)

UTF-16 kod birimi uzunluk önekli JSON/JSPB akışlarını çözer (`final = true` anında yarım frame kalırsa `WP_ERR_FRAME_DECODE` / `FrameDecodeError` üretir):

- **C:** `wp_jspb_decoder_create` + `wp_jspb_decoder_feed` + `wp_jspb_decoder_destroy`
- **Python:** `JSPBFrameDecoder(prefix=")]}'\n\n", max_frame_units=8 * 1024 * 1024, length_includes_separator=True)` + `.feed(chunk, final=...)`
- **Rust:** `JspbDecoder::new(")]}'\n\n", 8 * 1024 * 1024, true)?` + `.feed(chunk, final_chunk)?`
- **Node.js:** `new JspbDecoder({ prefix: ")]}'\n\n", maxFrameUnits: 8 * 1024 * 1024, lengthIncludesSeparator: true })` + `.feed(chunk, finalChunk)`

[Yukarı dön](#konu-dizini)

---

## Ortak Yardımcılar: LZ4, `Retry-After`, Sentinel ve C Ayırıcıları

- **Sınırlı LZ4 Sıkıştırma / Açma** *(Python’da Firefox `.jsonlz4` açılışını da hızlandırır)*:
  - **C:** `wp_lz4_compress` / `wp_lz4_decompress` *(çıkış sınırı aşılırsa `WP_ERR_BUFFER_TOO_SMALL` döner)*
  - **Rust:** `lz4_compress(bytes)` / `lz4_decompress(bytes, max_output_len)`
  - **Node.js:** `lz4Compress(buf)` / `lz4Decompress(buf, maxOutputLen)`
- **HTTP `Retry-After` Ayrıştırıcı** *(saniye veya HTTP tarih biçimlerini milisaniyeye çevirir)*:
  - **C:** `wp_retry_after_parse` · **Python:** `parse_retry_after` · **Rust:** `parse_retry_after_ms` · **Node.js:** `parseRetryAfterMs`
- **ChatGPT Sentinel:** **C:** `wp_sentinel_fnv1a_utf8`, `wp_sentinel_solve_pow`, `wp_sentinel_pow_result_free` · **Rust:** `sentinel_fnv1a_utf8` · **Node.js:** `sentinelFnv1aUtf8`
- **Özel Bellek Ayırıcıları (`wp_allocator_t` — C99):**
  `wp_runtime_t`, `wp_cancel_token_t`, `wp_sse_decoder_t` ve `wp_jspb_decoder_t` oluştururken özel `wp_allocator_t` (`alloc`, `realloc`, `free`, `userdata`) vererek bellek havuzu, arena veya sızıntı sayacı bağlayabilirsin (`benchmarks/bench_common.c` örnektir). `NULL` sistem ayırıcısını kullanır.

[Yukarı dön](#konu-dizini)

---

## Python Olay Veriyolu (`provider.events` — `EventBus` / `AsyncEventBus`)

Python’da `WebAIProvider` (`EventBus`) ve `AsyncWebAIProvider` (`AsyncEventBus`) (`flowevent`), dinleyici hatalarını yalıtarak (`ErrorPolicy.ISOLATE`) `EventEnvelope` olayları yayımlar. **Gizlilik kuralı gereği olaylar asla mesaj metni, dosya gövdesi veya oturum çerezi taşımaz.**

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

| Olay Grubu | Yayımlanma Anı | Temel Yük Alanları |
| --- | --- | --- |
| `provider.opening` / `opened` / `open_failed` | Oturum açılış aşamaları | `error_type` *(hatada)* |
| `provider.closing` / `closed` / `close_failed` | Oturum kapanış aşamaları | `error_type` *(hatada)* |
| `collection.read.completed` | Başarılı uzak okuma başına | `collection`, `operation`, `items` |
| `collection.changed` | Onaylı create / update / delete | `collection`, `action`, `items` |
| `chat.prepared` / `created` / `branched` / `moved` | Sohbet yaşam döngüsü | Başlık veya hedef ID |
| `chat.send.started` / `completed` / `cancelled` / `failed` | Mesaj gönderim aşamaları | `message_id` / `error_type` |
| `project.created` / `updated` / `deleted` | Proje mutasyonları | `title` *(created / updated)* |
| `project.attachment.added` / `removed` | Proje eki mutasyonları | `attachment_id`, `kind` |

#### Olay Yük Anahtarları (`metadata["payload"]`)

- `provider.open_failed` / `provider.close_failed` / `chat.send.failed`: `{"error_type"}`
- `collection.read.completed`: `{"collection", "operation", "items", "complete", "include_projects", "started_ns"}`
- `collection.changed`: `{"collection", "action", "items", "confirmed_ns"}`
- `chat.send.completed`: `{"message_id"}`
- `project.created` / `project.updated`: `{"title"}`
- `project.attachment.added` / `removed`: `{"attachment_id", "kind"}` / `{"attachment_id"}`

[Yukarı dön](#konu-dizini)

---

## Tanılama ve Yerel Benchmarklar

- **Python `SendTiming`:** İstem veya kimlik verisi tutmadan adım sürelerini milisaniye cinsinden toplar:
  ```python
  from webaiprovider.core.timing import SendTiming, use_send_timing

  timing = SendTiming(provider.id)
  with use_send_timing(timing):
      resp = await provider.ask("Merhaba")
  durations_ms, counters = timing.snapshot()
  ```
- **Saf C99 Çevrimdışı Benchmark ve Değişmezlik Paketi (`wp_benchmarks`):** `v3.0.0` ile eski Python/`pyperf` benchmarkları yerini modüler saf C99 paketine bıraktı (`frames`, `compression`, `sentinel`, `auth`, `transport`, `providers`, 4-thread `concurrency` + `CancelToken` sızıntı doğrulaması ve `browser_auth`). Ayrıntılar için [benchmarks/README.md](../../benchmarks/README.md) kılavuzuna bak.

[Yukarı dön](#konu-dizini)

---

[← Önceki: 04 · Sağlayıcı Rehberleri](provider-guides.md) · **Sonraki:** [06 · Araçlar ve Derin Araştırma →](tools-and-deep-research.md)
