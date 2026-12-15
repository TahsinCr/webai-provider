# WebAI Provider Çok Dilli Belgeleri (v3.0.0)

**WebAI Provider (`v3.0.0`)**; **ChatGPT**, **Claude**, **Gemini** ve **Grok** web oturumlarıyla çalışmak için geliştirilmiş çok dilli bir istemci paketidir. Çekirdek katmanda saf **C99 ABI sunan ortak bir C++20 yerel motoru (`libwebaiprovider`)** yer alır; üzerinde ise **Python** (`webai-provider`), **Rust** (`webaiprovider`) ve **Node.js** (`webaiprovider`) bağlamaları ile yerel tarayıcı profili keşfi ve çerez okuma için isteğe bağlı masaüstü **browser-auth** eklentileri (`libwebaiprovider_browser_auth`, `webaiprovider-browser-auth`, `@webaiprovider/browser-auth`) bulunur.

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
            PY_SDK["Python 3.10+ (webai-provider + _core)"]
            RS_SDK["Rust (webaiprovider + sys)"]
            JS_SDK["Node.js 18+ (webaiprovider N-API v8 + TS)"]
        end
        subgraph AuthAddons["İsteğe Bağlı Masaüstü Eklentileri (WP_BUILD_ADDONS)"]
            direction TB
            C_AUTH["C: libwebaiprovider_browser_auth"]
            PY_AUTH["Python: webaiprovider-browser-auth"]
            RS_AUTH["Rust: webaiprovider-browser-auth"]
            JS_AUTH["Node.js: @webaiprovider/browser-auth"]
        end
    end

    subgraph ABI["2 · Taşınabilir C99 ABI Sınırı"]
        direction LR
        CORE_ABI["Çekirdek C99 ABI: Runtime · CancelToken · Account · Client · Chats · Models · Frames · LZ4"]
        AUTH_ABI["Tarayıcı Yetki C99 ABI (browser_auth.h): Profiller · SQLite Çerez · Loopback CDP"]
    end

    subgraph Native["3 · Yerel C++20 ve C99 Çekirdek (libwebaiprovider)"]
        direction LR
        CONC["Runtime, SingleFlight ve CancelToken (CURLSH* Havuzu · 300 sn BoundedCache)"]
        TRANS["libcurl HTTP/2 ve WebSocket (DNS-Sabitli SSRF · yyjson · LZ4)"]
        ENGINES["Sağlayıcı Motorları ve Çözücüler (ChatGPT Sentinel C99 · Claude · Gemini JSPB · Grok)"]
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

Tüm rehberlerde ortak iş akışları tutarlı biçimde alt alta **C (`C99 ABI`) → Python → Rust → Node.js** sırasıyla anlatılır; ardından yalnızca ilgili dile özgü ileri düzey yetenekler ele alınır.

| Doküman | İçerik |
| --- | --- |
| **[01 · Başlangıç ve Hesaplar](getting-started.md)** | C/CMake, Python, Rust, Node.js kurulum/derleme; `browser-auth` (`list_profiles`, `extract_cookies`, `cdp_extract_cookies`); `Account`, `Client` ve Python `CredentialStore` / `from_login()`. |
| **[02 · Sohbetler, Yanıtlar ve Akış](chats-and-streaming.md)** | `wp_chats_send_stream` / `op.stream()` / `chats().send_stream` / `chats.stream()` ile canlı akış, işbirlikli iptal, sohbet CRUD + dallandırma ve Python `MessageOperation`, `ResponseParts`, `wait_for()`, `chat.hooks`, `Attachment`. |
| **[03 · Modeller ve Projeler](models-and-projects.md)** | 4 dilde `models.list` + zorunlu yenileme (`force_refresh`) ve `projects.list_page`; Python `ModelRef`, `Models` katmanları, `Projects` CRUD ve `project.attachments`. |
| **[04 · Sağlayıcı Rehberleri](provider-guides.md)** | ChatGPT (`memory_share`, `move_to(None)`, C99 Sentinel, CDP), Claude (org keşfi, dosya uzantıları), Gemini (`OSID`, `RotateCookies`, `GeminiNotebooks`), Grok (`assets.grok.com`, kotalar). |
| **[05 · Hatalar, Transport ve Olaylar](events-transport-and-errors.md)** | Birleşik hata hiyerarşisi (`wp_status_t` → `WebAIProviderError` → `ErrorKind` → JS alt sınıfları), C yerel transport & WebSocket, SSE/JSPB çözücüler, LZ4, `Retry-After`, özel C ayırıcılar (`wp_allocator_t`), Python `EventBus` ve `SendTiming`. |
| **[06 · Araçlar ve Derin Araştırma](tools-and-deep-research.md)** | 4 dilde `WP_TOOL_*` / `ToolKind` / `Tool` seçimi ve `research.cancel`; Python `DeepResearchTool`, plan onayı (`start_research()`, `wait_research()`) ve `Artifact` yardımcıları. |
| **[07 · Ses ve Konuşmayı Metne Çevirme](audio-and-transcription.md)** | 4 dilde `audio.limits`, C ile WebSocket iletişimi ve Python’un `provider.audio` işlevleri (`transcribe()`, `transcribe_stream()`, `session()`, `inspect()`, `validate()`). |
| **[08 · Çok Dilli API Başvuru Kartı](api-reference.md)** | C99 (`webaiprovider.h`, `transport.h`, `browser_auth.h`), Python (`webaiprovider`), Rust (`webaiprovider`) ve Node.js (`webaiprovider` & `@webaiprovider/browser-auth`) yan yana API özeti. |
| **[09 · Yerel Çekirdek Mimarisi](native-core.md)** | Depo dizin yapısı, C99 ABI ve `-DWP_BUILD_ADDONS=OFF` mobil izolasyon kuralları, eşzamanlılık denkliği, dil bağlamaları ve çok dilli yayın hedefleri. |

[Yukarı dön](#konu-dizini)

---

## Diller Arası Yüzey Denkliği (C, Python, Rust, Node.js)

**C99 ABI (`libwebaiprovider`)**; C, C++20, Rust, Node.js ve Python’daki `webaiprovider._core` hızlandırma köprüsü tarafından paylaşılan taşınabilir yerel tabandır. **Python (`webai-provider`)** SDK’sı bu tabanın üzerine ek olarak nesne yönelimli kapsamlı kaynak sınıflarını (`Chat`, `Message`, `Response`, `Project`, `AudioCollection`, `EventBus`, `OperationHooks`) ekler.

| Özellik Alanı | C99 ABI (`webaiprovider.h`) | Python (`webai-provider`) | Rust (`webaiprovider`) | Node.js (`webaiprovider`) |
| --- | --- | --- | --- | --- |
| **Runtime, Account ve Client Yaşam Döngüsü** | `wp_runtime_t`, `wp_account_t`, `wp_client_t` | `WebAIAccount`, `WebAIProvider` / `AsyncWebAIProvider` | `Runtime`, `Account`, `Client` / `AsyncClient` *(senkron & motordan bağımsız asenkron)* | `Runtime`, `Account`, `Client` |
| **Çerez Politikası ve SHA-256 Parmak İzi** | `wp_cookie_policy_*`, `wp_account_session_fingerprint` | `WebAIAccount.fingerprint_for` *(yerel C hızlı yolu)* | `cookie_policy_*`, `account.session_fingerprint()` | `cookiePolicyInfo`, `cookiePolicyValidate`, `account.sessionFingerprint()` |
| **Canlı Akış ve İşbirlikli İptal** | `wp_chats_send_stream`, `wp_cancel_token_t` | `op.stream()`, `chat.ask()`, `op.cancel()` | `client.chats().send_stream()`, `async_client.chats().stream()` (`ChatStream`), `CancelToken` | `client.chats.stream()` (`async function*`), `sendStream()`, `CancelToken` |
| **Sohbet Listeleme / Okuma / Ad / Sil / Dallandırma** | `wp_chats_{list_page,get,rename,delete,branch}` | Tam `ChatsCollection` + `chat.move_to()` | `client.chats().{list_page,get,rename,delete,branch}` | `client.chats.{listPage,get,rename,delete,branch}` |
| **Model Kataloğu ve Yenileme** | `wp_models_list(client, force_refresh, ...)` | `provider.models` + `Models` + statik kataloglar | `client.models().list(force_refresh)` | `client.models.list(forceRefresh)` |
| **Projeler / Workspace / Notebook** | `wp_projects_list_page` *(JSON sayfası)* | `list`, `create`, `update`, `delete`, `instruction`, `attachments` | `client.projects().list_page` *(JSON sayfası)* | `client.projects.listPage` *(JSON sayfası)* |
| **Araçlar (`WebSearch`, `ImageGen`, `DeepResearch`)** | `wp_tool_kind_t` + `wp_research_cancel` | Tipli `Tool` sınıfları + `response.research` | `ToolKind` + `client.research().cancel` | `ToolKind` + `client.research.cancel` |
| **Ses ve Konuşmayı Metne Çevirme** | `wp_audio_limits` | Tam `provider.audio` (`transcribe`, `transcribe_stream`, `session`, `inspect`, `validate`, `limits`) | `client.audio().limits()` | `client.audio.limits()` |
| **SSE / JSPB Çözücüler ve LZ4** | `wp_sse_decoder_*`, `wp_jspb_decoder_*`, `wp_lz4_*`, `wp_retry_after_parse` | `SSEFrameDecoder`, `JSPBFrameDecoder`, `.jsonlz4`, `parse_retry_after` *(`_core` kullanır)* | `SseDecoder`, `JspbDecoder`, `lz4_*`, `parse_retry_after_ms` | `SseDecoder`, `JspbDecoder`, `lz4Compress`/`Decompress`, `parseRetryAfterMs` |
| **Alt Seviye HTTP / WebSocket Transport** | `wp_transport_*`, `wp_ws_*`, `wp_transport_vtable_t`, `wp_allocator_t` | `provider.transport` (`HTTPTransport`, `HttpSession`, `TransportConfig`) | `ClientOptions` *(transport ayarları & proxy)* | `Client` seçenekleri *(origin, TLS, zaman aşımı)* |
| **Tarayıcı Çerez Eklentisi (`WP_BUILD_ADDONS`)** | `libwebaiprovider_browser_auth` (`browser_auth.h`) | `webaiprovider-browser-auth` + `from_browser()` / `from_login()` | `webaiprovider-browser-auth` crate | `@webaiprovider/browser-auth` paketi |

[Yukarı dön](#konu-dizini)

---

## Sağlayıcı Özellik Matrisi

Çalışma anında açık bir istemcide yetenekleri `wp_client_has_capability` (C), `provider.capabilities` (Python), `client.has_capability` (Rust) veya `client.hasCapability` (Node.js) ile denetleyebilirsin:

| Özellik | ChatGPT | Claude | Gemini | Grok |
| --- | :---: | :---: | :---: | :---: |
| Sohbet, geçmiş, ad değiştirme, silme, geçici sohbet | Evet | Evet | Evet | Evet |
| Model keşfi (`CAP_MODELS`) | Evet | Evet | Evet | Evet |
| Efor seçimi (`CAP_EFFORT`) | Evet | Evet | Evet | Hayır |
| Mesaj düzenleme ve yeniden deneme (`MESSAGE_EDIT` / `MESSAGE_RETRY`) | Evet | Evet | Evet | Evet |
| Sohbet dallandırma (`CHAT_BRANCH`) | Evet | Hayır | Evet | Hayır |
| Projeler ve proje ekleri *(Python CRUD; yerel listeleme)* | Evet | Evet | Evet *(Notebook)* | Evet *(Workspace)* |
| Sohbeti projeye taşıma *(Python SDK)* | Evet | Evet | Hayır | Evet |
| Sohbeti projeden çıkarma *(Python SDK)* | Evet | Hayır | Hayır | Hayır |
| Web araması (`WEB_SEARCH`) | Evet | Evet | Evet | Evet |
| Görsel üretimi (`IMAGE_GENERATION`) | Evet | Hayır | Evet | Evet |
| Derin araştırma (`DEEP_RESEARCH`) | Evet | Hayır | Evet | Hayır |
| Konuşmayı metne çevirme (`TRANSCRIBE`) | Evet *(300 sn / 4 MiB)* | Evet *(600 sn)* | Evet *(210 sn / oto-16 kHz)* | Evet *(istemci sınırı yok)* |
| İstem/sohbet dosya sınırı | 10 dosya · 512 MiB *(görsel 20 MiB, tablo 50 MiB)* | 20 dosya (sohbet) · 30 MiB *(belirli uzantılar)* | 10 dosya · 100 MiB *(video 2 GiB)* | 10 dosya · 3 MiB *(toplam 10 MiB, belge/kod)* |

[Yukarı dön](#konu-dizini)

---

## Dillere Göre Çalışma Modelleri

- **C99 (`libwebaiprovider`) ve C++20 (`webaiprovider.hpp`):**
  `wp_chats_send_stream()` çağıran thread üzerinde non-blocking `libcurl` (`curl_multi_poll` + `curl_multi_wakeup`) sürer ve frame’ler çözüldükçe geri çağırmanı anında tetikler. Çok thread’li servisler tek bir `wp_runtime_t*` nesnesini (`CURLSH*` bağlantı/DNS/çerez havuzunu) thread’ler arasında paylaşabilir ve başka bir thread’den `wp_cancel_token_cancel()` ile aktif aktarımı milisaniyeler içinde kesebilir.
- **Python (`webai-provider`):**
  - *Senkron (`WebAIProvider`, `ChatGPTWebAIProvider`, ...):* Arka planda gizli bir `asyncio` olay döngüsü açmaz; doğrudan çağıran thread üzerinde çalışır. CLI araçları, Flask/Django ve düz Python script’leri için idealdir.
  - *Asenkron (`AsyncWebAIProvider`, `AsyncChatGPTWebAIProvider`, ...):* `asyncio` tabanlıdır; paralel sohbet akışları ve FastAPI/aiohttp için uygundur (örtüşen `chat.responses.list()` çağrılarını tek ağ isteğinde birleştirir). İki mod da SSE/JSPB çözümleme, LZ4, SHA-256 parmak izi, `Retry-After`, Sentinel ve isteğe bağlı tarayıcı çerez okumayı derlenmiş `webaiprovider._core` / `webaiprovider_browser_auth` C uzantılarına aktarır.
- **Rust (`webaiprovider`):**
  Hem **senkron (`Client`)** hem de harici çalıştırıcı bağımlılığı olmadan **motordan bağımsız asenkron (`AsyncClient` / `ChatStream`)** `Send + Sync` sarmalayıcıları, gömülü `webaiprovider::sys` modülünü ve `Result<T, WebAIError>` dönüşlerini sunar. Yalnızca standart `std::future::Future` + `std::task::Waker` ve `CancelToken` (`Drop` üzerinde anında iptal) kullandığı için `tokio`, `smol`, `async-std`, `tauri` ve tüm GUI döngülerinde `.await` doğrudan çalışır.
- **Node.js (`webaiprovider`):**
  Tüm G/Ç çağrıları (`client.open()`, `client.close()`, `client.chats.stream()`, `sendStream()`, `listPage()`, `models.list()`, `projects.listPage()`, `audio.limits()`, `research.cancel()`) Node-API (`napi_async_work` + `napi_threadsafe_function`) üzerinden **libuv işçi havuzunda** yürür; V8 ana olay döngüsünü kilitlemeden standart `Promise` ve `async function*` üreteçleri sunar.

[Yukarı dön](#konu-dizini)

---

**Sonraki:** [01 · Başlangıç ve Hesaplar →](getting-started.md)
