# WebAI Provider Çok Dilli Belgeleri

**WebAI Provider**; **ChatGPT**, **Claude**, **Gemini** ve **Grok** web oturumlarıyla çalışmak için geliştirilmiş çok dilli bir istemci paketidir. Çekirdek katmanda saf **C99 ABI sunan ortak bir C++20 yerel motoru (`libwebaiprovider`)** yer alır; üzerinde ise tam özellik denkliğine sahip ince **Python** (`webai-provider`), **Rust** (`webai-provider`) ve **Node.js** (`webai-provider`) bağlamaları ile yerel tarayıcı profili keşfi, çerez/CDP çıkarma ve etkileşimli giriş için isteğe bağlı masaüstü **browser-auth** eklentileri (`libwebaiprovider_browser_auth`, `webaiprovider-browser-auth`, `webai-provider-browser-auth`) bulunur.

> **Sorumluluk Notu:** Sağlayıcıların web siteleri, kapalı web protokolleri ve hesap limitleri önceden haber verilmeksizin değişebilir. Bu proje bağımsızdır; OpenAI, Anthropic, Google veya xAI ile resmi bir bağlantısı yoktur.

---

## Konu Dizini

- [Mimariye Genel Bakış](#mimariye-genel-bakış)
- [Nereden Başlamalısın?](#nereden-başlamalısın)
- [Doküman Haritası](#doküman-haritası)
- [Diller Arası Yüzey Denkliği (C, Python, Rust, Node.js)](#diller-arası-yüzey-denkliği-c-python-rust-nodejs)
- [Sağlayıcı Özellik Matrisi](#sağlayıcı-özellik-matrisi)
- [Dillere Göre Çalışma Modelleri](#dillere-göre-çalışma-modelleri)

---

## Mimariye Genel Bakış

```mermaid
flowchart TB
    subgraph Apps["1 · Dil SDK'ları ve Masaüstü Eklentileri"]
        direction LR
        subgraph LangCore["Ana İstemci Bağlamaları"]
            direction TB
            C_SDK["C / C++20 (webaiprovider.h / .hpp)"]
            PY_SDK["Python 3.10+ (webai-provider ince _core cephesi)"]
            RS_SDK["Rust (webai-provider Senkron + AsyncWebAIProvider)"]
            JS_SDK["Node.js 18+ (webai-provider WebAIProvider N-API + TS)"]
        end
        subgraph AuthAddons["İsteğe Bağlı Masaüstü Eklentileri (WP_BUILD_ADDONS)"]
            direction TB
            C_AUTH["C: libwebaiprovider_browser_auth"]
            PY_AUTH["Python: webaiprovider-browser-auth"]
            RS_AUTH["Rust: webai-provider-browser-auth"]
            JS_AUTH["Node.js: @webai-provider/browser-auth"]
        end
    end

    subgraph ABI["2 · Taşınabilir C99 ABI Sınırı"]
        direction LR
        CORE_ABI["Çekirdek C99 ABI: Runtime · CancelToken · Account · Client · Chats · Projects · Audio · Research · Sentinel"]
        AUTH_ABI["Tarayıcı Yetki C99 ABI (browser_auth.h): Profiller · SQLite Çerez · CDP · Etkileşimli Giriş"]
    end

    subgraph Native["3 · Yerel C++20 ve C99 Çekirdek (libwebaiprovider)"]
        direction LR
        CONC["Runtime, SingleFlight ve CancelToken (CURLSH* Havuzu · 300 sn BoundedCache)"]
        TRANS["libcurl HTTP/2 ve WebSocket (DNS-Sabitli SSRF · yyjson · LZ4)"]
        ENGINES["Sağlayıcılar, Sentinel VM, Ses ve Araştırma Motorları (ChatGPT · Claude · Gemini JSPB · Grok)"]
    end

    subgraph External["4 · Sağlayıcılar ve Yerel Tarayıcı Depoları"]
        direction LR
        WEB["chatgpt.com · claude.ai · gemini.google.com · grok.com"]
        BROWSERS["Yerel Tarayıcı Profilleri / Sistem Anahtarlığı / Chromium CDP"]
    end

    C_SDK & PY_SDK & RS_SDK & JS_SDK --> CORE_ABI
    C_AUTH & PY_AUTH & RS_AUTH & JS_AUTH --> AUTH_ABI

    CORE_ABI --> CONC & TRANS & ENGINES
    AUTH_ABI --> BROWSERS
    AUTH_ABI -. "CDP WebSocket çekirdekteki wp_ws_* yapısını kullanır" .-> TRANS

    CONC <--> TRANS
    TRANS <--> ENGINES
    ENGINES <--> WEB
```

> `-DWP_BUILD_ADDONS=OFF` ile yapılandırılan mobil ve sunucu derlemeleri `AuthAddons` ile SQLite bağımlılığını tamamen dışarıda bırakır; tam `libwebaiprovider` çekirdeği eksiksiz çalışır.

Fiziksel dizin yerleşimi, eşzamanlılık garantileri ve tasarım kuralları için [09 · Yerel Çekirdek Mimarisi](native-core.md) belgesine bakabilirsin.

[Yukarı dön](#konu-dizini)

---

## Nereden Başlamalısın?

- **İlk kurulum ve bağlantı için:** **C**, **Python**, **Rust** veya **Node.js** kurulumunu yapıp isteğe bağlı `browser-auth` eklentileriyle ya da doğrudan çerezlerle ilk istemi göndermek için [01 · Başlangıç ve Hesaplar](getting-started.md) rehberine git.
- **Canlı akış veya arayüz geliştiriyorsan:** Token deltalarını, düşünme bloklarını, ortak iptali (`wp_cancel_token_t` / `CancelToken` / `operation.cancel()`) ve sohbet dallandırmayı görmek için [02 · Sohbetler, Yanıtlar ve Akış](chats-and-streaming.md) rehberini aç.
- **Modeller ve projeler üzerinde çalışıyorsan:** Model kataloğu, 300 saniyelik önbellek ve projeler için [03 · Modeller ve Projeler](models-and-projects.md) belgesini oku.
- **Sağlayıcı farklarını incelemek için:** ChatGPT, Claude, Gemini ve Grok protokol ayrıntıları için [04 · Sağlayıcı Rehberleri](provider-guides.md) sayfasına bak.
- **Özel transport, frame çözücü, bellek ayırıcı veya hata kurtarma için:** [05 · Hatalar, Transport ve Olaylar](events-transport-and-errors.md) rehberini incele.
- **Web araması, görsel üretimi veya Derin Araştırma için:** [06 · Araçlar ve Derin Araştırma](tools-and-deep-research.md) rehberine geç.
- **Konuşmayı metne çevirme (STT) için:** [07 · Ses ve Konuşmayı Metne Çevirme](audio-and-transcription.md) rehberine bak.
- **Tam C imzaları, Python sınıfları, Rust struct’ları ve TypeScript tipleri için:** [08 · Çok Dilli API Başvuru Kartı](api-reference.md) sayfasını kullan.
- **Depo dizin yapısı, C99 ABI sınırları ve mobil izolasyonu için:** [09 · Yerel Çekirdek Mimarisi](native-core.md) rehberini incele.

[Yukarı dön](#konu-dizini)

---

## Doküman Haritası

Tüm rehberlerde ortak iş akışları tutarlı biçimde alt alta **C (`C99 ABI`), Python, Rust ve Node.js** için ayrı ayrı anlatılır; ardından yalnızca ilgili dile özgü ileri düzey yetenekler ele alınır.

| Doküman | Kapsam |
| --- | --- |
| **[01 · Başlangıç ve Hesaplar](getting-started.md)** | Kurulum, `browser-auth`, `Account`, `Client` ve depolar |
| **[02 · Sohbetler, Yanıtlar ve Akış](chats-and-streaming.md)** | Akış, iptal, sohbet CRUD, dallandırma ve Python işlemleri |
| **[03 · Modeller ve Projeler](models-and-projects.md)** | Model katalogları, yenileme, proje CRUD ve ekler |
| **[04 · Sağlayıcı Rehberleri](provider-guides.md)** | ChatGPT, Claude, Gemini ve Grok protokol notları |
| **[05 · Hatalar, Transport ve Olaylar](events-transport-and-errors.md)** | Hata hiyerarşisi, yerel HTTP/WS, çözücüler, `EventBus`, zamanlama |
| **[06 · Araçlar ve Derin Araştırma](tools-and-deep-research.md)** | Araç seçimi, Derin Araştırma yaşam döngüsü ve çıktılar |
| **[07 · Ses ve Konuşmayı Metne Çevirme](audio-and-transcription.md)** | `audio.limits`, WebSocket akışı ve `provider.audio` diktesi |
| **[08 · Çok Dilli API Başvuru Kartı](api-reference.md)** | Dört dil ve eklentiler için yan yana API dizini |
| **[09 · Yerel Çekirdek Mimarisi](native-core.md)** | Depo yapısı, C99 ABI sınırı, eşzamanlılık ve paketleme |

#### Bölüm Ayrıntıları

- **01 · Başlangıç ve Hesaplar:** C/CMake, Python, Rust, Node.js kurulum ve derleme adımları; `browser-auth` (`list_profiles`, `extract_cookies`, `cdp_extract_cookies`); `Account`, `Client` ile Python `CredentialStore` ve `from_login()`.
- **02 · Sohbetler, Yanıtlar ve Akış:** `wp_chats_send_stream` / `op.stream()` / `chats().send_stream` / `chats.stream()` ile canlı akış, işbirlikli iptal, sohbet CRUD + dallandırma; Python `MessageOperation`, `ResponseParts`, `wait_for()`, `chat.hooks` ve `Attachment`.
- **03 · Modeller ve Projeler:** 4 dilde `models.list`, zorunlu yenileme (`force_refresh`) ve `projects.list_page`; Python `ModelRef`, `Models` katmanları, `Projects` CRUD ve `project.attachments`.
- **04 · Sağlayıcı Rehberleri:** ChatGPT (`memory_share`, `move_to(None)`, C99 Sentinel, CDP), Claude (organizasyon keşfi, dosya uzantıları), Gemini (`OSID`, `RotateCookies`, `GeminiNotebooks`) ve Grok (`assets.grok.com`, kotalar).
- **05 · Hatalar, Transport ve Olaylar:** Birleşik hata hiyerarşisi (`wp_status_t` -> `WebAIProviderError` -> `ErrorKind` -> JS alt sınıfları), C yerel transport & WebSocket, SSE/JSPB çözücüler, LZ4, `Retry-After`, özel C ayırıcılar (`wp_allocator_t`), Python `EventBus` ve `SendTiming`.
- **06 · Araçlar ve Derin Araştırma:** 4 dilde `WP_TOOL_*` / `ToolKind` / `Tool` seçimi ve `research.cancel`; Python `DeepResearchTool`, plan onayı (`start_research()`, `wait_research()`) ve `Artifact` yardımcıları.
- **07 · Ses ve Konuşmayı Metne Çevirme:** 4 dilde `audio.limits`, C ile WebSocket iletişimi ve Python’un `provider.audio` işlevleri (`transcribe()`, `transcribe_stream()`, `session()`, `inspect()`, `validate()`).
- **08 · Çok Dilli API Başvuru Kartı:** C99 (`webaiprovider.h`, `transport.h`, `browser_auth.h`), Python (`webai-provider`), Rust (`webai-provider`) ve Node.js (`webai-provider` & `@webai-provider/browser-auth`) yan yana API özeti.
- **09 · Yerel Çekirdek Mimarisi:** Depo dizin yapısı, C99 ABI ve `-DWP_BUILD_ADDONS=OFF` mobil izolasyon kuralları, eşzamanlılık denkliği, dil bağlamaları ve çok dilli yayın hedefleri.

[Yukarı dön](#konu-dizini)

---

## Diller Arası Yüzey Denkliği (C, Python, Rust, Node.js)

**C99 ABI (`libwebaiprovider`)**; C, C++20, Rust, Node.js ve Python’daki `webaiprovider._core` hızlandırma köprüsü tarafından paylaşılan taşınabilir yerel tabandır. Bu temel üzerinde dört SDK’nın tamamı birleşik ve sıkı tipli **`WebAIProvider` / `AsyncWebAIProvider`** cephelerini, somut sağlayıcı alt sınıflarını (`ChatGPTWebAIProvider`, `ClaudeWebAIProvider`, `GeminiWebAIProvider`, `GrokWebAIProvider`), elle yazılmış statik model kataloglarını (`ChatGPTModels`, `ClaudeModels`, `GeminiModels`, `GrokModels`, `Models`), birleşik `Audio` / `AsyncAudio` arayüzünü ve `EventBus` yapısını sunar.

| Özellik Alanı | C99 ABI | Python | Rust | Node.js |
| --- | --- | --- | --- | --- |
| **Yaşam Döngüsü** | `wp_runtime_t` / `wp_client_t` | `WebAIProvider` | `WebAIProvider` / `AsyncWebAIProvider` | `WebAIProvider` |
| **Çerez ve Parmak İzi** | `wp_cookie_policy_*` | `fingerprint_for` | `cookie_policy_*` | `cookiePolicy*` |
| **Akış ve İptal** | `wp_chats_send_stream` | `op.stream()` | `send()` + `ChatStream` | `chats.stream()` |
| **Sohbet CRUD ve Dal** | `wp_chats_*` | `ChatsCollection` | `chats().*` | `chats.*` |
| **Model Kataloğu** | `wp_models_list` | `provider.models` | `models().*` | `models.*` |
| **Projeler ve Ekler** | `wp_projects_*` | `ProjectsCollection` | `projects().*` | `projects.*` |
| **Araçlar ve Araştırma** | `wp_research_*` | `Tool` + `.research` | `research().*` | `research.*` |
| **Ses ve Dikte** | `wp_audio_*` | `provider.audio` | `audio().*` | `audio.*` |
| **Sentinel ve Çözücüler** | `wp_sentinel_runtime_*` | `_core.SentinelRuntime` | `SentinelRuntime` | `SentinelRuntime` |
| **HTTP / WebSocket** | `wp_transport_*` / `wp_ws_*` | `TransportConfig` | `ClientOptions` | `ProviderOptions` |
| **Tarayıcı Eklentisi** | `libwebaiprovider_browser_auth` | `from_browser()` / `from_login()` | `webaiprovider_browser_auth` | `@webai-provider/browser-auth` |

#### Alana Göre API Ayrıntıları

- **Runtime, Account ve Provider Yaşam Döngüsü:**
  C99 (`wp_runtime_t`, `wp_account_t`, `wp_account_verify`, `wp_client_t`) · C++20 (`WebAIProvider` / `AsyncWebAIProvider`) · Python (`WebAIAccount`, `WebAIProvider` / `AsyncWebAIProvider`) · Rust (`Runtime`, `Account`, `WebAIProvider<P>` / `AsyncWebAIProvider<P>`, `verify_account`) · Node.js (`Runtime`, `Account`, `WebAIProvider<P>`, `verifyAccount`).
- **Çerez Politikası ve SHA-256 Parmak İzi:**
  C99 (`wp_cookie_policy_*`, `wp_account_session_fingerprint`) · Python (`WebAIAccount.fingerprint_for`) · Rust (`cookie_policy_*`, `account.session_fingerprint()`) · Node.js (`cookiePolicyInfo`, `cookiePolicyValidate`, `account.sessionFingerprint()`).
- **Canlı Akış, Ekler ve İşbirlikli İptal:**
  C99 (`wp_chats_send_stream` içinde `attachments`, `project_id`, `tool_timeout_ms`; `wp_cancel_token_t`) · Python (`op.stream()`, `chat.ask()`, `files=`, `op.cancel()`) · Rust (`send()` builder ile `attachment`, `project_id`, `tool_timeout_ms`; `ChatStream`, `CancelToken`) · Node.js (`chats.send()` / `stream()` içinde `attachments`, `projectId`, `toolTimeoutMs`; `CancelToken` / `AbortSignal`).
- **Sohbet Hazırlama / Liste / Okuma / Ad / Sil / Dal / Taşı:**
  C99 (`wp_chats_{prepare,list_page,get,rename,delete,branch,move_to_project,download_resource}`) · Python (tam `ChatsCollection` + `chat.move_to()`) · Rust (`chats().{prepare,list_chats,get,rename,delete,branch,move_to_project,download_resource}`) · Node.js (`chats.{prepare,list,get,rename,delete,branch,moveToProject,download}`).
- **Model Kataloğu ve Yenileme:**
  C99 (`wp_models_list(client, force_refresh, ...)`) · Python (`provider.models` + `Models`) · Rust (`models().catalog()` / `list()` / `find()`) · Node.js (`models.{catalog,list,find}`).
- **Projeler / Workspace / Notebook ve Ekler:**
  C99 (`wp_projects_{list_page,list_chats,options,get,create,update,delete}`, `wp_projects_attachments_*`) · Python (tam `ProjectsCollection`: `list`, `create`, `update`, `delete`, `attachments`, `chats`) · Rust (`projects().{list_projects,list_chats,options,get,create,update,delete,list/upload/delete_attachment}`) · Node.js (`projects.{list,listChats,options,get,create,update,delete,listAttachments,uploadAttachment,deleteAttachment}`).
- **Araçlar (`WebSearch`, `ImageGen`, `DeepResearch`):**
  C99 (`wp_tool_kind_t` + `wp_research_{start,approve,poll,cancel}`) · Python (tipli `Tool` sınıfları + `response.research`) · Rust (`ToolKind` + `research().{start,approve,poll,cancel}`) · Node.js (`ToolKind` + `research.{start,approve,poll,cancel}`).
- **Ses ve Konuşmayı Metne Çevirme:**
  C99 (`wp_audio_{limits,open_stream,stream_push,stream_finish,stream_cancel,transcribe,transcribe_stream}`) · Python (`provider.audio`: `transcribe`, `transcribe_stream`, `session`, `limits`) · Rust (`audio().{limits_info,open_stream,transcribe,transcribe_stream}` + `AudioStream`) · Node.js (`audio.{limits,openStream,transcribe,transcribeStream}` + `AudioStream`).
- **Sentinel VM ve SSE / JSPB / LZ4 Bileşenleri:**
  C99 (`wp_sentinel_runtime_*`, `wp_sse_decoder_*`, `wp_jspb_decoder_*`, `wp_lz4_*`, `wp_retry_after_parse`) · Python (`_core.SentinelRuntime`, `SSEFrameDecoder`, `JSPBFrameDecoder`, `parse_retry_after`) · Rust (`SentinelRuntime`, `SseDecoder`, `JspbDecoder`, `lz4_*`, `parse_retry_after_ms`) · Node.js (`SentinelRuntime`, `SseDecoder`, `JspbDecoder`, `lz4Compress`/`Decompress`, `parseRetryAfterMs`).
- **Alt Seviye HTTP / WebSocket Transport:**
  C99 (`wp_transport_*`, `wp_ws_*`, `wp_transport_vtable_t`, `wp_allocator_t`) · Python (`TransportConfig` + yerel `libcurl` motoru) · Rust (`ClientOptions`: `origin`, `proxy`, zaman aşımı, TLS) · Node.js (`ClientOptions` / `ProviderOptions`: `origin`, `proxy`, zaman aşımı, TLS).
- **Tarayıcı Çerez Eklentisi (`WP_BUILD_ADDONS`):**
  C99 (`libwebaiprovider_browser_auth`: `list_profiles`, `extract_cookies*`, `cdp_extract_cookies`, `login_interactive`) · Python (`webaiprovider-browser-auth` + `from_browser()` / `from_login()`) · Rust (`webai-provider-browser-auth`: `list_profiles`, `extract_cookies*`, `cdp_extract_cookies*`, `login_interactive*`) · Node.js (`@webai-provider/browser-auth`: `listProfiles`, `extractCookies*`, `cdpExtractCookies`, `loginInteractive`).

[Yukarı dön](#konu-dizini)

---

## Sağlayıcı Özellik Matrisi

Çalışma anında açık bir istemcide yetenekleri `wp_client_has_capability` (C), `provider.capabilities` (Python), `client.has_capability` (Rust) veya `client.hasCapability` (Node.js) ile denetleyebilirsin; dört dil SDK'sı da aynı yerel çekirdek motorlarını kullanır:

| Özellik | ChatGPT | Claude | Gemini | Grok |
| --- | :---: | :---: | :---: | :---: |
| Sohbet, geçmiş, ad değiştirme, silme, geçici sohbet | Evet | Evet | Evet | Evet |
| Model keşfi (`CAP_MODELS`) | Evet | Evet | Evet | Evet |
| Efor seçimi (`CAP_EFFORT`) | Evet | Evet | Evet | Hayır |
| Mesaj düzenleme ve yeniden deneme (`MESSAGE_EDIT` / `MESSAGE_RETRY`) | Evet | Evet | Evet | Evet |
| Sohbet dallandırma (`CHAT_BRANCH`) | Evet | Hayır | Evet | Hayır |
| Projeler, seçenekler ve proje ekleri | Evet | Evet | Evet *(Notebook)* | Evet *(Workspace)* |
| Sohbeti projeye taşıma | Evet | Evet | Hayır | Evet |
| Sohbeti projeden çıkarma | Evet | Hayır | Hayır | Hayır |
| Web araması (`WEB_SEARCH`) | Evet | Evet | Evet | Evet |
| Görsel üretimi (`IMAGE_GENERATION`) | Evet | Hayır | Evet | Evet |
| Derin araştırma (`DEEP_RESEARCH`) | Evet | Hayır | Evet | Hayır |
| Konuşmayı metne çevirme (`TRANSCRIBE`) | Evet *(300 sn)* | Evet *(600 sn)* | Evet *(210 sn)* | Evet |
| İstem/sohbet dosya sınırı | 10 · 512 MiB | 20 · 30 MiB | 10 · 100 MiB | 10 · 3 MiB |

#### Matris Notları ve Dosya Limitleri

- **Projeler (`Notebook` / `Workspace`):** Gemini üzerinde projeler Notebook’lara, Grok üzerinde ise Workspace’lere karşılık gelir.
- **Konuşmayı Metne Çevirme (`TRANSCRIBE`):** ChatGPT sınırı `300 sn / 4 MiB`; Claude sınırı `600 sn`; Gemini sınırı `210 sn` (otomatik 16 kHz yeniden örnekleme ile); Grok’ta istemci tarafı süre sınırı uygulanmaz.
- **İstem ve Sohbet Dosya Limitleri:**
  - ChatGPT: en fazla 10 dosya, `512 MiB` (görseller `20 MiB`, tablolar `50 MiB`).
  - Claude: sohbet başına en fazla 20 dosya, `30 MiB` (yalnızca izinli uzantılar).
  - Gemini: en fazla 10 dosya, `100 MiB` (video `2 GiB`).
  - Grok: en fazla 10 dosya, dosya başı `3 MiB` (`10 MiB` toplam, yalnızca belge ve kod biçimleri).

[Yukarı dön](#konu-dizini)

---

## Dillere Göre Çalışma Modelleri

- **C99 (`libwebaiprovider`) ve C++20 (`webaiprovider.hpp`):**
  `wp_chats_send_stream()` çağıran thread üzerinde non-blocking `libcurl` (`curl_multi_poll` + `curl_multi_wakeup`) sürer ve frame’ler çözüldükçe geri çağırmanı anında tetikler. Canlı ses akışı (`wp_audio_open_stream`) arka plan iş parçacığında çalışır ve `wp_transcription_event_t` olaylarını güvenle iletir.
- **Python (`webai-provider`):**
  - *İnce Yerel Cephe:* Hem senkron (`WebAIProvider`, `ChatGPTWebAIProvider`, ...) hem `asyncio` (`AsyncWebAIProvider`, `AsyncChatGPTWebAIProvider`, ...) katmanları tüm protokol yürütmeyi, Sentinel PoW/VM hesaplarını, konuşmadan metne ses motorlarını, HTTP/WebSocket taşımayı ve çerez çözmeyi doğrudan derlenmiş `webaiprovider._core` ve `webaiprovider_browser_auth._native` C uzantılarına devreder; nesne modelini, tipli hataları ve `flowevent` tabanlı `EventBus` / `AsyncEventBus` yapısını bozmadan korur.
- **Rust (`webai-provider`):**
  Harici crate bağımlılığı olmadan hem **senkron (`WebAIProvider<P>`, `Audio`)** hem de **motordan bağımsız asenkron A2 (`AsyncWebAIProvider<P>`, `AsyncAudio`, `AsyncMessageOperation`)** `Send + Sync` API'leri, mühürlü yetenek trait'leri (`SupportsBranch`, `SupportsMoveToProject`, `SupportsMemoryShare`, `SupportsProjects`, `SupportsWebSearch`, `SupportsImageGen`, `SupportsDeepResearch`, `SupportsAudio`), statik tipli model katalogları, bağımsız `EventBus` ve `Result<T, WebAIError>` dönüşlerini sunar. Asenkron G/Ç paylaşımlı C A2 reaktöründe (`Reactor::shared()`) çalışır ve `tokio`, `smol`, `async-std`, `tauri` ve tüm GUI döngülerinde `.await` doğrudan çalışır.
- **Node.js (`webai-provider`):**
  Birleşik jenerik `WebAIProvider<P>` ve somut alt sınıflar (`ChatGPTWebAIProvider`, `ClaudeWebAIProvider`, `GeminiWebAIProvider`, `GrokWebAIProvider`), statik tipli model katalogları (`ChatGPTModels`, `ClaudeModels`, `GeminiModels`, `GrokModels`, `Models`), bağımsız `EventBus` (`ErrorPolicy`), `AbortSignal`, `[Symbol.asyncDispose]`, C99 `inspect()` destekli `Audio`, `SentinelRuntime`, C99 tabanlı `MemoryCredentialStore` / `FileCredentialStore` (`0o600` + `O_NOFOLLOW`) ve tam TypeScript tanımları sunar. Tüm asenkron HTTP/SSE/WebSocket G/Ç işlemleri yerel **A2 harici reaktörü** (`uv_poll_init_socket` + `uv_timer_t` + `unref`'li `uv_async_t`) üzerinden doğrudan Node.js'in kendi **libuv olay döngüsünde** istek başına **sıfır ek OS thread** ile yürür.

[Yukarı dön](#konu-dizini)

---

**Sonraki:** [01 · Başlangıç ve Hesaplar →](getting-started.md)
