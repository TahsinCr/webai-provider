[← Önceki: 05 · Hatalar, Transport ve Olaylar](events-transport-and-errors.md) · [Belge Haritası](README.md) · [Sonraki: 07 · Ses ve Konuşmayı Metne Çevirme →](audio-and-transcription.md)

# 06 · Araçlar ve Derin Araştırma

**C**, **Python**, **Rust** ve **Node.js** üzerinden mesaj gönderiminde araç seçimini (`WebSearch`, `ImageGeneration`, `DeepResearch`) yapabilir, aktif Derin Araştırma oturumunu her dilden iptal edebilir (`research.cancel`) ve Python tarafında etkileşimli `DeepResearchTool` / `GeminiDeepResearchTool` yaşam döngüsü ile `Artifact` yardımcılarını kullanabilirsin.

---

## Konu Dizini

- [Sağlayıcılara Göre Araç Desteği](#sağlayıcılara-göre-araç-desteği)
- [Araç Etkinleştirme ve Araştırma İptali (`C` → `Python` → `Rust` → `Node.js`)](#araç-etkinleştirme-ve-araştırma-iptali-c--python--rust--nodejs)
- [Python Web Araması (`WebSearchTool`)](#python-web-araması-websearchtool)
- [Python Görsel Üretimi ve Çıktılar (`ImageGenerationTool` ve `Artifact`)](#python-görsel-üretimi-ve-çıktılar-imagegenerationtool-ve-artifact)
- [Python Derin Araştırma Yaşam Döngüsü (`DeepResearchTool` ve `GeminiDeepResearchTool`)](#python-derin-araştırma-yaşam-döngüsü-deepresearchtool-ve-geminideepresearchtool)
  - [Plan Onayı, Bekleme ve Raporlar (`response.research`)](#plan-onayı-bekleme-ve-raporlar-responseresearch)
  - [Araştırma Akış Olayları (`ResearchPlanReady` ve `ResearchProgressEvent`)](#araştırma-akış-olayları-researchplanready-ve-researchprogressevent)

---

## Sağlayıcılara Göre Araç Desteği

Sağlayıcılar istek atmadan önce seçilen aracı `wp_client_capabilities` / `provider.capabilities` üzerinden doğrular; desteklenmeyen araçlarda `WP_ERR_FEATURE_UNAVAILABLE` / `FeatureUnavailable` döner:

| Araç | Yetenek | ChatGPT | Gemini | Grok | Claude |
| --- | --- | :---: | :---: | :---: | :---: |
| `WP_TOOL_WEB_SEARCH` / `WebSearchTool()` | `WEB_SEARCH` | Evet | Evet | Evet | Evet |
| `WP_TOOL_IMAGE_GENERATION` / `ImageGenerationTool()` | `IMAGE_GENERATION` | Evet | Evet | Evet | Hayır |
| `WP_TOOL_DEEP_RESEARCH` / `DeepResearchTool(...)` | `DEEP_RESEARCH` | Evet | Evet | Hayır | Hayır |
| `GeminiDeepResearchTool(auto_start=False, sources=...)` *(Python)* | `DEEP_RESEARCH` | Hayır | Evet | Hayır | Hayır |

- **Claude** tarafında `web_search_v0` tamamlama isteklerinde varsayılan olarak etkindir.
- `GeminiDeepResearchTool` gibi sağlayıcıya özel bir aracı başka sağlayıcıya veya genel `WebAIProvider` sınıfına vermek Python’da `UnsupportedOperationError` üretir.
- Python’da `tool_timeout=` parametresi pozitif sayı (`int` / `float`, saniye) veya `None` kabul eder.

[Yukarı dön](#konu-dizini)

---

## Araç Etkinleştirme ve Araştırma İptali (`C` → `Python` → `Rust` → `Node.js`)

**C**, **Rust** ve **Node.js** gönderim ayarlarında `wp_tool_kind_t` / `ToolKind` verilir; alıntılar `WP_EVENT_SOURCE_DISCOVERED`, üretilen görseller/dosyalar `WP_EVENT_ARTIFACT_DISCOVERED`, Derin Araştırma planları ise `WP_EVENT_RESEARCH_PLAN_READY` / `WP_EVENT_RESEARCH_PROGRESS` olaylarıyla gelir. Aktif bir araştırmayı kimliğiyle (`session_id`) kesmek için `research.cancel` çağrılır:

### 1. C (`C99 ABI`)

```c
wp_chat_send_options_t opts;
wp_chat_send_options_init(&opts);
opts.prompt = WP_STR_LIT("Son WASI 0.2 yol haritasını kaynaklarıyla özetle.");
opts.tool = WP_TOOL_WEB_SEARCH; /* veya WP_TOOL_IMAGE_GENERATION / WP_TOOL_DEEP_RESEARCH */
opts.temporary = 1;

wp_timing_snapshot_t timing = {.struct_size = sizeof(timing)};
wp_chats_send_stream(client, &opts, stream_cb, NULL, &timing, &err);

/* Gerektiğinde çalışan Derin Araştırma oturumunu iptal et: */
wp_research_cancel(client, WP_STR_LIT("<session_id>"), &err);
```

### 2. Python (`webai-provider`)

```python
response = await chat.ask(
    "Son WASI 0.2 yol haritasını kaynaklarıyla özetle.",
    tool=WebSearchTool(),
    tool_timeout=60.0,
)
# Aktif araştırmayı iptal etmek için:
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

client.chats().send_stream("WASI 0.2 yol haritasını kaynaklarıyla özetle.", &opts, |ev| {
    if ev.kind == StreamEventKind::SourceDiscovered {
        println!("Kaynak metadata: {}", ev.metadata_json);
    } else if ev.kind == StreamEventKind::OutputDelta {
        print!("{}", ev.text);
    }
    true
})?;
client.research().cancel("<session_id>")?;

// Asenkron (`AsyncClient`) — `From<&ChatSendOptions>` araç, temporary ve cancel_token'ı korur:
// let mut stream = async_client.chats().stream("WASI 0.2 özeti", &AsyncChatSendOptions::from(&opts));
// while let Some(ev) = stream.next().await { ... }
// async_client.research().cancel("<session_id>").await?;
```

### 4. Node.js (`webai-provider`)

```js
import { StreamEventKind, ToolKind } from "webai-provider";

for await (const ev of client.chats.stream("WASI 0.2 yol haritasını kaynaklarıyla özetle.", {
  tool: ToolKind.WebSearch,
  temporary: true,
})) {
  if (ev.kind === StreamEventKind.SourceDiscovered) {
    console.log("Kaynak:", ev.metadataJson);
  } else if (ev.kind === StreamEventKind.OutputDelta) {
    process.stdout.write(ev.text);
  }
}

await client.research.cancel("<session_id>");
```

[Yukarı dön](#konu-dizini)

---

## Python Web Araması (`WebSearchTool`)

```python
from webaiprovider import AsyncChatGPTWebAIProvider, WebAIAccount, WebAIProviderType, WebSearchTool

account = WebAIAccount.from_browser(WebAIProviderType.CHATGPT)

async with AsyncChatGPTWebAIProvider(account) as provider:
    chat = await provider.chats.create("Web Araması", temporary=True)
    response = await chat.ask("Python 3.13.0 resmi çıkış tarihi nedir?", tool=WebSearchTool())

    print(response.text)
    for source in response.sources:
        print(source.title, source.url, f"cited={source.cited}")
```

`Source.cited`, sağlayıcının doğrudan alıntıladığı kaynakları ayırıp ayırmadığına göre `True`, `False` veya `None` olur.

[Yukarı dön](#konu-dizini)

---

## Python Görsel Üretimi ve Çıktılar (`ImageGenerationTool` ve `Artifact`)

```python
from webaiprovider import GeminiWebAIProvider, ImageGenerationTool, WebAIAccount, WebAIProviderType

account = WebAIAccount.from_browser(WebAIProviderType.GEMINI)

with GeminiWebAIProvider(account) as provider:
    chat = provider.chats.create("Görseller", temporary=True)
    response = chat.ask(
        "Düz beyaz arka plan üzerinde sade kırmızı bir daire çiz.",
        tool=ImageGenerationTool(),
    )

    for artifact in response.artifacts:
        if artifact.mime_type.startswith("image/"):
            data = chat.download(artifact)
            # Satır içi gömülü çıktıysa: artifact.read_bytes() / artifact.save("circle.png")
            print(artifact.name, artifact.mime_type, len(data))
```

- Yalnızca görsel dönen yanıtlarda `response.parts` boş kalıp `response.artifacts` dolu olabilir.
- **ChatGPT** üzerinde `temporary=True` sohbetlerde görsel üretimi desteklenmez; normal sohbet açıp sonra silebilirsin.
- **Gemini** tarafında üretilen görseller, satır içi Canvas belgeleri (`immersive_entry_chip`) ve kod çalıştırma çıktıları (`contribution.usercontent.google.com`) da `response.artifacts` üzerinden indirilebilir.

[Yukarı dön](#konu-dizini)

---

## Python Derin Araştırma Yaşam Döngüsü (`DeepResearchTool` ve `GeminiDeepResearchTool`)

### Plan Onayı, Bekleme ve Raporlar (`response.research`)

- **`auto_start=False`** *(varsayılan)*: Araştırma planını üretip onay bekler (`ResearchStatus.WAITING_FOR_APPROVAL`); `response.research.plan` incelendikten sonra `response.start_research()` çağrılır.
- **`auto_start=True`**: Destekleniyorsa planı otomatik başlatır.
- Gemini’de kaynak seçimi için `GeminiDeepResearchTool(auto_start=False, sources=...)` kullanılır: `DeepResearchSources.WEB` (`"web"`), `DeepResearchSources.CHAT` (`"chat"`), `DeepResearchSources.WEB_AND_CHAT` (`"web_and_chat"`).

`response.research` (`ResearchState`) üzerinde `status` (`PLANNING`, `WAITING_FOR_APPROVAL`, `RUNNING`, `PAUSED`, `COMPLETED`, `CANCELLED`, `FAILED`), `plan` (`plan_id`, `title`, `steps`, `countdown_seconds`), `session_id`, `conversation_id`, `message_id` bulunur. Kontrol metotları: `start_research(*, timeout=None)`, `pause_research()`, `cancel_research()`, `wait_research(*, timeout=None)`.

```python
from webaiprovider import AsyncGeminiWebAIProvider, ResearchStatus, WebAIAccount, WebAIProviderType
from webaiprovider.providers.gemini import DeepResearchSources, GeminiDeepResearchTool

account = WebAIAccount.from_browser(WebAIProviderType.GEMINI)

async with AsyncGeminiWebAIProvider(account) as provider:
    chat = await provider.chats.create("Derin Araştırma")
    response = await chat.ask(
        "Python 3.13 free-threading mimarisini karşılaştır.",
        tool=GeminiDeepResearchTool(auto_start=False, sources=DeepResearchSources.WEB_AND_CHAT),
        tool_timeout=180.0,
    )

    if response.research and response.research.status == ResearchStatus.WAITING_FOR_APPROVAL:
        print("Plan:", response.research.plan)
        response = await response.start_research()

    final = await response.wait_research(timeout=300.0)
    print(final.text)
    for artifact in final.artifacts:
        if artifact.mime_type == "text/markdown":
            artifact.save("rapor.md")
```

### Araştırma Akış Olayları (`ResearchPlanReady` ve `ResearchProgressEvent`)

`operation.stream()` akışında araştırma aşamaları `ResearchPlanReady(plan, state)` ve `ResearchProgressEvent(status, message, state)` olaylarıyla izlenir.

### Çok Dilli Araştırma Yaşam Döngüsü (`C` → `Rust` → `Node.js`)

Tam Derin Araştırma yaşam döngüsü (`start` → `approve` → `poll` → `cancel`) ve tur başı `tool_timeout_ms` tüm dillerde doğrudan `libwebaiprovider` üzerinde yürür:

- **C (`C99 ABI`):** `wp_research_start(client, prompt, chat_id, model_id, cancel_tok, &session_json, &err)`, `wp_research_approve(...)`, `wp_research_poll(...)`, `wp_research_cancel(...)`
- **Rust (`webai-provider`):**
  ```rust
  let session = async_client.research().start("Asenkron motorları karşılaştır", None, None, None).await?;
  let approved = async_client.research().approve(&session.session_id, Some(&session.chat_id), None).await?;
  let updated = async_client.research().poll(&approved.session_id, Some(&approved.chat_id), None).await?;
  ```
- **Node.js (`webai-provider`):**
  ```ts
  const session = await provider.research.start("Asenkron motorları karşılaştır");
  const approved = await provider.research.approve(session.sessionId, { chatId: session.chatId });
  const updated = await provider.research.poll(approved.sessionId, { chatId: approved.chatId });
  ```

[Yukarı dön](#konu-dizini)

---

[← Önceki: 05 · Hatalar, Transport ve Olaylar](events-transport-and-errors.md) · **Sonraki:** [07 · Ses ve Konuşmayı Metne Çevirme →](audio-and-transcription.md)
