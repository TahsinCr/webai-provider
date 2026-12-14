[← Önceki: 01 · Başlangıç ve Hesaplar](getting-started.md) · [Belge Haritası](README.md) · [Sonraki: 03 · Modeller ve Projeler →](models-and-projects.md)

# 02 · Sohbetler, Yanıtlar, Canlı Akış ve İptal

Bu rehber **C**, **Python**, **Rust** ve **Node.js** üzerinde gerçek zamanlı token akışını (`ThinkingDelta` / `OutputDelta` / `SourceDiscovered` / `ArtifactDiscovered` / `GenerationEnd`), işbirlikli iptali ve sohbet yönetimini (`list`, `get`, `rename`, `delete`, `branch`); ek olarak Python’daki yüksek seviye `Chat`, `MessageOperation`, `ResponseParts`, `wait_for()`, `chat.hooks` ve `Attachment` API’lerini ele alır.

---

## Konu Dizini

- [Canlı Yanıt Akışı (`C` → `Python` → `Rust` → `Node.js`)](#canlı-yanıt-akışı-c--python--rust--nodejs)
  - [Ortak Akış Olayları ve İşlem Durumları](#ortak-akış-olayları-ve-işlem-durumları)
  - [Zamanlama Metrikleri (`wp_timing_snapshot_t` / `TimingSnapshot`)](#zamanlama-metrikleri-wp_timing_snapshot_t--timingsnapshot)
- [İşbirlikli İptal ve Erken Sonlandırma](#işbirlikli-iptal-ve-erken-sonlandırma)
- [Sohbet Yönetimi ve Dallandırma (`C` → `Python` → `Rust` → `Node.js`)](#sohbet-yönetimi-ve-dallandırma-c--python--rust--nodejs)
- [Python Yüksek Seviye Sohbet ve Operasyon Rehberi](#python-yüksek-seviye-sohbet-ve-operasyon-rehberi)
  - [Koleksiyon Sorguları (`list`, `find`, `search`, `first`, `last`, `single`) ve `get_with_responses`](#koleksiyon-sorguları-list-find-search-first-last-single-ve-get_with_responses)
  - [`chat.ask()`, `prepare()`, `move_to()`, `download()`, `Attachment` ve `Message`](#chatask-prepare-move_to-download-attachment-ve-message)
  - [`response.parts`, `sources`, `artifacts`, Düzenleme ve Yeniden Deneme (`chat.responses`)](#responseparts-sources-artifacts-düzenleme-ve-yeniden-deneme-chatresponses)
  - [`wait_for()`, Akışı Duraklatma, `op.cancel()` ve `chat.hooks`](#wait_for-akışı-duraklatma-opcancel-ve-chathooks)

---

## Canlı Yanıt Akışı (`C` → `Python` → `Rust` → `Node.js`)

Tüm bağlamalar sağlayıcı yanıtlarını bellekte biriktirmeden parça parça iletir. Yeni sohbet açabilir (`chat_id` boş), mevcut sohbete devam edebilir (`chat_id = "..."`), geçici/gizli sohbet seçebilir (`temporary = 1` / `true`), model/efor belirtebilir veya bir `ToolKind` ekleyebilirsin.

### 1. C (`C99 ABI`)

```c
#include <stdio.h>
#include "webaiprovider/webaiprovider.h"

static int stream_cb(const wp_stream_event_t *ev, void *userdata) {
    (void)userdata;
    switch (ev->kind) {
        case WP_EVENT_THINKING_DELTA:
            printf("[Düşünme] %.*s", (int)ev->text.len, ev->text.data);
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
            printf("\n--- Üretim tamamlandı ---\n");
            break;
        default:
            break;
    }
    fflush(stdout);
    return 0; /* sıfır dışı dönüş akışı iptal eder */
}

void send_chat_message(wp_client_t *client, wp_cancel_token_t *cancel) {
    wp_chat_send_options_t opts;
    wp_chat_send_options_init(&opts);
    opts.prompt = WP_STR_LIT("Sıfır kopyalamalı frame çözümlemeyi üç maddede açıkla.");
    opts.chat_id = WP_STR_LIT("");         /* boş = yeni sohbet */
    opts.temporary = 1;                    /* geçici / gizli sohbet */
    opts.tool = WP_TOOL_NONE;
    opts.cancel_token = cancel;

    wp_timing_snapshot_t timing = {.struct_size = sizeof(timing)};
    wp_error_t err;
    wp_error_init(&err);

    wp_status_t rc = wp_chats_send_stream(client, &opts, stream_cb, NULL, &timing, &err);
    if (rc != WP_OK) {
        fprintf(stderr, "Akış hatası (%s): %.*s\n", err.code,
                (int)err.message_len, err.message ? err.message : "");
    } else {
        printf("TTFB=%.1f ms, toplam=%.1f ms\n", timing.first_byte_ms, timing.total_ms);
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
        chat = await provider.chats.create("Kod İnceleme", temporary=True)
        chat.hooks.on(OperationEvent.SOURCE_DISCOVERED, lambda ev: print("Kaynak:", ev.source.url))

        op = chat.responses.create(
            "Bu dosyada olası hata risklerini incele.",
            attachments=[Attachment.from_path("app.py")],
        )
        async for event in op.stream():
            if isinstance(event, ThinkingDelta):
                print(f"[Düşünme] {event.delta}", end="", flush=True)
            elif isinstance(event, OutputDelta):
                print(event.delta, end="", flush=True)
            elif isinstance(event, GenerationEnd):
                print("\n--- Üretim tamamlandı ---")

        response = await op.wait()
        print(
            "Düşünme bloğu sayısı:", len(response.parts.list(lambda p: isinstance(p, ThinkingPart)))
        )

        await chat.prepare()
        followup = await chat.ask("İlk sorunu örnekle düzelt.").wait()
        print(followup.text)


asyncio.run(main())
```

### 3. Rust (`webaiprovider`)

Senkron (`Client`) ve motordan bağımsız asenkron (`AsyncClient` / `ChatStream` — erken `drop` veya `cancel()` soketi anında iptal eder):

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
        "Sıfır kopyalamalı frame çözümlemeyi üç maddede açıkla.",
        &opts,
        |ev| {
            match ev.kind {
                StreamEventKind::ThinkingDelta => print!("[Düşünme] {}", ev.text),
                StreamEventKind::OutputDelta => print!("{}", ev.text),
                StreamEventKind::GenerationEnd => println!("\n--- Üretim tamamlandı ---"),
                _ => {}
            }
            true // devam etmek için true; iptal (ErrorKind::Cancelled) için false
        },
    )?;

    println!("Toplam: {:.1} ms (yeniden kullanım={})", timing.total_ms, timing.connections_reused);
    Ok(())
}

pub async fn run_stream_async(client: &AsyncClient) -> webaiprovider::Result<()> {
    let opts = AsyncChatSendOptions {
        model: Some("gpt-5".to_string()),
        temporary: true,
        ..Default::default()
    };
    let mut stream = client.chats().stream("Sıfır kopyalamalı frame çözümlemeyi özetle.", &opts);
    while let Some(item) = stream.next().await {
        let ev = item?;
        if ev.kind == StreamEventKind::OutputDelta {
            print!("{}", ev.text);
        }
    }
    if let Some(timing) = stream.timing() {
        println!("\nToplam: {:.1} ms", timing.total_ms);
    }
    // Mevcut senkron ChatSendOptions'tan kayıpsız dönüşüm (`cancel_token` dahil)
    // ve tek seferde metin toplama (`collect_text().await`):
    // let yanit = client.chats().stream("Hızlı test", &AsyncChatSendOptions::from(&sync_opts)).collect_text().await?;
    Ok(())
}
```

> **Geri çağırma polaritesi:** C’de `wp_stream_event_cb` devam etmek için `0`, durmak için sıfır dışı döndürür. Rust `FnMut(StreamEvent) -> bool` kapanışında ise devam etmek için `true`, kesmek için `false` döndürülür.

### 4. Node.js (`webaiprovider`)

Node.js, libuv arka plan akışı üzerinde **iki** kullanım biçimi sunar (`async function* stream()` ve `TimingSnapshot` döndüren `sendStream`):

```js
import { StreamEventKind, ToolKind } from "webaiprovider";

// Seçenek A: async iterator (`for await`)
for await (const ev of client.chats.stream("Sıfır kopyalamalı frame çözümlemeyi özetle.", {
  temporary: true,
  tool: ToolKind.None,
})) {
  if (ev.kind === StreamEventKind.ThinkingDelta) process.stdout.write(`[Düşünme] ${ev.text}`);
  else if (ev.kind === StreamEventKind.OutputDelta) process.stdout.write(ev.text);
  else if (ev.kind === StreamEventKind.GenerationEnd) console.log("\n--- Üretim tamamlandı ---");
}

// Seçenek B: geri çağırma + TimingSnapshot dönüşü
const timing = await client.chats.sendStream(
  "Son noktayı bir örnekle aç.",
  (ev) => {
    if (ev.kind === StreamEventKind.OutputDelta) process.stdout.write(ev.text);
    return true; // erken durdurmak için false döndür
  },
  { temporary: true }
);
console.log(`\nİlk bayt: ${timing.firstByteMs.toFixed(1)} ms, toplam: ${timing.totalMs.toFixed(1)} ms`);
```

### Ortak Akış Olayları ve İşlem Durumları

Her mesaj gönderimi `operation_state` alanını şu sırayla günceller: `PENDING (0)` → `PREPARING (1)` → `SENDING (2)` → `STREAMING (3)` → `COMPLETED (4)` | `FAILED (5)` | `CANCELLED (6)`.

| Akış Olayı (`C` / `Python` / `Rust` / `Node.js`) | Temel Veri | Anlamı |
| --- | --- | --- |
| `WP_EVENT_THINKING_BEGIN` / `THINKING_BEGIN` / `ThinkingBegin` | `part_id` | Akıl yürütme bloğu başladı. |
| `WP_EVENT_THINKING_DELTA` / `THINKING_DELTA` / `ThinkingDelta` | `part_id`, `text` (`delta`) | Akıl yürütme metni parçası geldi. |
| `WP_EVENT_THINKING_REPLACE` / `THINKING_REPLACE` / `ThinkingReplace` | `part_id`, `text` | Düşünme bloğunun tamamı değişti. |
| `WP_EVENT_THINKING_END` / `THINKING_END` / `ThinkingEnd` | `part_id`, `text` | Düşünme bloğu kapandı. |
| `WP_EVENT_OUTPUT_BEGIN` / `OUTPUT_BEGIN` / `OutputBegin` | `part_id` | Görünür yanıt bloğu başladı. |
| `WP_EVENT_OUTPUT_DELTA` / `OUTPUT_DELTA` / `OutputDelta` | `part_id`, `text` (`delta`) | Görünür yanıt metni parçası geldi. |
| `WP_EVENT_OUTPUT_REPLACE` / `OUTPUT_REPLACE` / `OutputReplace` | `part_id`, `text` | Görünür yanıt bloğu güncellendi. |
| `WP_EVENT_OUTPUT_END` / `OUTPUT_END` / `OutputEnd` | `part_id`, `text` | Bir metin bloğu bitti (aynı turda yeni blok gelebilir). |
| `WP_EVENT_GENERATION_END` / `GENERATION_END` / `GenerationEnd` | — | Model içerik üretimini bitirdi. |
| `WP_EVENT_VERIFICATION_BEGIN` / `VERIFICATION_BEGIN` / `VerificationBegin` | — | Üretim sonrası sunucu doğrulaması başladı. |
| `WP_EVENT_RESPONSE_PARTS_RESOLVED` / `RESPONSE_PARTS_RESOLVED` / `ResponsePartsResolved` | `metadata_json` / `parts` | Doğrulanmış nihai parça dizisi çözüldü. |
| `WP_EVENT_SOURCE_DISCOVERED` / `SOURCE_DISCOVERED` / `SourceDiscovered` | `metadata_json` / `source` | Alıntı/kaynak bağlantısı bulundu. |
| `WP_EVENT_ARTIFACT_DISCOVERED` / `ARTIFACT_DISCOVERED` / `ArtifactDiscovered` | `metadata_json` / `artifact` | Üretilen görsel, Canvas belgesi veya dosya çıktısı bulundu. |
| `WP_EVENT_RESEARCH_PLAN_READY` / `RESEARCH_PLAN_READY` / `ResearchPlanReady` | `metadata_json` / `plan` | Derin Araştırma planı hazırlandı. |
| `WP_EVENT_RESEARCH_PROGRESS` / `RESEARCH_PROGRESS` / `ResearchProgress` | `research_status`, `text` | Derin Araştırma ilerleme durumu. |
| `WP_EVENT_TOOL_EVENT` / `TOOL_EVENT` / `ToolEvent` | `part_id`, `text`, `metadata_json` | Araç/eklenti çağrısı veya çıktısı geldi. |
| `WP_EVENT_STATUS_TERMINAL` / `STATUS_TERMINAL` / `StatusTerminal` | `operation_state`, `metadata_json` | Son durum (`completed`, `failed`, `cancelled`). |

### Zamanlama Metrikleri (`wp_timing_snapshot_t` / `TimingSnapshot`)

C (`wp_timing_snapshot_t`), Rust (`TimingSnapshot`) ve Node.js (`TimingSnapshot`), akış tamamlandığında `dns_ms`, `tcp_connect_ms`, `tls_connect_ms`, `ready_ms`, `first_byte_ms`, `response_wait_ms`, `total_ms`, `connections_reused` ve `connections_opened` metriklerini otomatik doldurur. Python’da canlı gönderimlerde `response.timing` (`TimingMetrics`) ve isteğe bağlı `SendTiming` kullanılır (bkz. [05 · Hatalar, Transport ve Olaylar](events-transport-and-errors.md)).

[Yukarı dön](#konu-dizini)

---

## İşbirlikli İptal ve Erken Sonlandırma

C, Rust ve Node.js hiyerarşik `CancelToken` ağaçlarını `curl_multi_wakeup()` ile destekler; üst token iptal edildiğinde aktif ağ soketi zaman aşımını beklemeden anında kesilir (`WP_ERR_CANCELLED` / `ErrorKind::Cancelled` / `OperationCancelledError`). Ayrıca akış geri çağırması içinden de erken durdurma yapılabilir.

- **C (`C99 ABI`):**
  ```c
  wp_cancel_token_t *parent = NULL, *child = NULL;
  wp_cancel_token_create(NULL, &parent, &err);
  wp_cancel_token_create_child(parent, NULL, &child, &err);
  /* Başka bir thread üzerinden iptal: */
  wp_cancel_token_cancel(parent); /* alt token'ı da işaretler ve libcurl'ü uyandırır */
  ```
- **Python (`webai-provider`):** `operation.cancel()` çağırın (veya `operation.stream()` döngüsünden `break` ile erken çıkın). `async` kodda iptalden sonra `operation` tamamlamasını bekleyin (`await`).
- **Rust (`webaiprovider`):** `let parent = CancelToken::new()?; let child = parent.child()?; parent.cancel();`
- **Node.js (`webaiprovider`):** `const token = new CancelToken(); setTimeout(() => token.cancel(), 5000);`

> **Not:** İstemci tarafında akış kesilse bile sunucuya ulaşmış bir istem sunucu geçmişine yazılmış olabilir.

[Yukarı dön](#konu-dizini)

---

## Sohbet Yönetimi ve Dallandırma (`C` → `Python` → `Rust` → `Node.js`)

Ortak çekirdek katmanı sayfalı sohbet listeleme, JSON detayı çekme, ad değiştirme, silme ve dallandırmayı (ChatGPT & Gemini; desteklemeyenlerde `WP_ERR_FEATURE_UNAVAILABLE` / `FeatureUnavailable`) sunar.

### 1. C (`C99 ABI`)

Sahipli JSON dizgelerini (`wp_owned_str_t`) işiniz bitince mutlaka `wp_owned_str_free()` ile serbest bırakın:

```c
wp_owned_str_t page_json = {0};
if (wp_chats_list_page(client, WP_STR_LIT(""), 20, &page_json, &err) == WP_OK) {
    wp_owned_str_free(&page_json);
}

wp_owned_str_t chat_json = {0};
if (wp_chats_get(client, WP_STR_LIT("<chat_id>"), &chat_json, &err) == WP_OK) {
    wp_owned_str_free(&chat_json);
}

wp_chats_rename(client, WP_STR_LIT("<chat_id>"), WP_STR_LIT("Yeni Başlık"), &err);

wp_owned_str_t branched_json = {0};
if (wp_chats_branch(client, WP_STR_LIT("<chat_id>"), WP_STR_LIT("<msg_id>"), &branched_json, &err) == WP_OK) {
    wp_owned_str_free(&branched_json);
}

wp_chats_delete(client, WP_STR_LIT("<chat_id>"), &err);
```

### 2. Python (`webai-provider`)

```python
recent = await provider.chats.list(limit=20, include_projects=True)
chat, responses = await provider.chats.get_with_responses("<chat_id>", limit=25)
await chat.rename("Yeni Başlık")
branched = await chat.branch(responses[-1].remote_id, title="Alternatif Dal")
await chat.delete()
```

### 3. Rust (`webaiprovider`)

Senkron (`Client`) ve `.await` ekleyen birebir aynı `AsyncClient` metotları:

```rust
let page_json = client.chats().list_page(None, 20)?;
let chat_json = client.chats().get("<chat_id>")?;
client.chats().rename("<chat_id>", "Yeni Başlık")?;
let branched_json = client.chats().branch("<chat_id>", "<message_id>")?;
client.chats().delete("<chat_id>")?;

// Asenkron eşdeğeri (`AsyncClient`):
// let page_json = async_client.chats().list_page(None, 20).await?;
// let chat_json = async_client.chats().get("<chat_id>").await?;
// async_client.chats().rename("<chat_id>", "Yeni Başlık").await?;
// let branched_json = async_client.chats().branch("<chat_id>", "<message_id>").await?;
// async_client.chats().delete("<chat_id>").await?;
```

### 4. Node.js (`webaiprovider`)

```js
const pageJson = await client.chats.listPage("", 20);
const chatJson = await client.chats.get("<chat_id>");
await client.chats.rename("<chat_id>", "Yeni Başlık");
const branchedJson = await client.chats.branch("<chat_id>", "<message_id>");
await client.chats.delete("<chat_id>");
```

[Yukarı dön](#konu-dizini)

---

## Python Yüksek Seviye Sohbet ve Operasyon Rehberi

Python SDK’sı ek olarak durumlu `Chat`/`AsyncChat`, `Message`/`AsyncMessage`, `Response`, `MessageOperation`, `OperationHooks` ve `Attachment` nesnelerini sunar.

### Koleksiyon Sorguları (`list`, `find`, `search`, `first`, `last`, `single`) ve `get_with_responses`

Tüm uzak koleksiyonlar (`chats`, `projects`, `responses`, `project.chats`, `project.attachments`) ortak sorgu arayüzüne sahiptir:

- **`provider.chats.create(title="New Chat", *, project=None, temporary=False)`:** Ağ isteği yapmadan yerelde sohbet hazırlar; uzak sohbet ilk mesaj gönderildiğinde oluşur. `temporary=True` geçmişe kaydedilmez, projeye taşınamaz ve koleksiyon-değişim olayı üretmez.
- **`list(predicate=None, *, limit=50, include_projects=False)`:** `limit=50` otomatik sayfalama yapar; `limit=0` ağ isteği atmaz (`[]`); `limit=None` tüm sayfaları okur; `include_projects=True` proje sohbetlerini de içerir.
- **`first(predicate=None)` / `last(predicate=None)` / `single(predicate=None)`:** `single()` birden fazla eşleşmede `AmbiguousMatchError` yükseltir.
- **`find(...)` / `search(...)`:** Başlık veya kimlik üzerinde büyük/küçük harf duyarsız arama (`exact`, `startswith`, `endswith` bayraklarından en fazla biri `True` olabilir).
- **`chats.get_with_responses(item_id, /, *, limit=50, include_projects=False)`:** Sohbeti ve son yanıtlarını **tek bir geçmiş okumasında** döndürür.

### `chat.ask()`, `prepare()`, `move_to()`, `download()`, `Attachment` ve `Message`

- **Senkron vs. Asenkron `chat.ask()`:** `Chat.ask()` çağıran thread’de bloklayarak doğrudan `Response` döndürür; `AsyncChat.ask()` ise hem `await` edilebilen hem `.stream()` / `.wait_for()` sunan `AsyncMessageOperation` verir.
- **`chat.prepare()`:** Sonraki tur öncesinde sohbetin gönderim kilidi altında devam bağlamını önceden ısıtır.
- **`chat.move_to(project)`:** ChatGPT, Claude ve Grok’ta desteklenir; yalnızca ChatGPT projeler arası taşıma ve `chat.move_to(None)` destekler.
- **`chat.download(target)`:** SSRF korumalı, yönlendirmesiz ve DNS sabitli indirici ile `Artifact` baytlarını indirir.
- **`Attachment` & `Message`:** `Attachment.from_path()`, `Attachment.from_bytes()`, `Attachment.from_text()`; `msg = Message(..., attachments=[...])` kurulduktan sonra `msg.edit("Yeni metin").wait()` ile düzenlenebilir.

### `response.parts`, `sources`, `artifacts`, Düzenleme ve Yeniden Deneme (`chat.responses`)

- **`response.text`:** Yalnızca görünür `TextPart` bloklarını sırayla birleştirir (`ThinkingPart` / `ToolPart` hariç).
- **`response.parts`:** Sıralı salt okunur `ThinkingPart`, `ToolPart` ve `TextPart` koleksiyonu.

| Metot | Parametreler | Açıklama |
| --- | --- | --- |
| `create` | `(message, *, model=None, attachments=None, **metadata)` | Yeni mesaj operasyonu hazırlar. |
| `edit` | `(target, new_content, *, model=None, **options)` | Ekleri koruyarak önceki mesajı düzenler. |
| `update` | `(target, *, content=None, model=None, **options)` | İçeriği `None` ise korur, model gibi seçenekleri günceller. |
| `retry` | `(target, *, model=None, **options)` | Seçilen yanıtı aynı veya başka bir modelle yeniden üretir. |
| `list` | `(predicate=None, *, limit=50, fresh=False)` | Geçmişi listeler (örtüşen async çağrılar `fresh=True` verilmedikçe tek isteği paylaşır). |
| `delete` | `(target)` | Yalnızca gönderilmemiş yerel taslakları siler. |

### `wait_for()`, Akışı Duraklatma, `op.cancel()` ve `chat.hooks`

`GENERATION_END` anında `operation.response`, `response.parts` ve `chat.responses` hemen güncellenir; ardından gelen doğrulama ve kaynak/çıktı güncellemeleri aynı `Response` nesnesine işlenir. Kesin bitiş için `wait()` veya `STATUS_TERMINAL` kullan:

```python
from webaiprovider import OperationEvent

operation = chat.responses.create("Sonucu üç maddede özetle.")
generated = await operation.wait_for(OperationEvent.GENERATION_END, timeout=5.0)
response = await operation.wait()
```

- `wait_for(..., timeout=..., after=...)`: Belirli bir olayı bekler (`NaN` reddedilir). Yerleşik senkron HTTP akışlarında zaman aşımı akışı açık park eder; daha sonra `wait()`, `stream()` veya yeni `wait_for()` ile devam edebilirsin (aynı sohbete yeni gönderim yapmadan önce park edilmiş işlemi tamamla ya da iptal et).
- **Kalıcı Kancalar (`chat.hooks` / `provider.hooks`):** `on()`, `before()`, `on_success()`, `on_error()`, `on_cancelled()`, `on_finally()`.

[Yukarı dön](#konu-dizini)

---

[← Önceki: 01 · Başlangıç ve Hesaplar](getting-started.md) · **Sonraki:** [03 · Modeller ve Projeler →](models-and-projects.md)
