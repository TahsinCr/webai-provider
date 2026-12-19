[← Önceki: 07 · Ses ve Konuşmayı Metne Çevirme](audio-and-transcription.md) · [Belge Haritası](README.md) · [Sonraki: 09 · Yerel Çekirdek Mimarisi →](native-core.md)

# 08 · Çok Dilli API Başvuru Kartı (v3.2.4)

Alanlara göre gruplanmış eksiksiz API başvuru rehberi. Her bölümde arayüzler aynı standart gruplamayla listelenir (**C (`C99 ABI` & `C++20`), Python (`webai-provider`), Rust (`webai-provider`), Node.js (`webai-provider`)**), ardından isteğe bağlı **`browser-auth`** eklentileri gelir.

---

## Konu Dizini

- [Sürüm ve Çekirdek Çalışma Zamanı (`Runtime` / `CancelToken` / `Allocator`)](#sürüm-ve-çekirdek-çalışma-zamanı-runtime--canceltoken--allocator)
- [Hesaplar, Çerezler ve Politikalar](#hesaplar-çerezler-ve-politikalar)
- [Tarayıcı Yetkilendirme Eklentileri (`browser-auth`)](#tarayıcı-yetkilendirme-eklentileri-browser-auth)
- [İstemci ve Sağlayıcı Oturumları](#istemci-ve-sağlayıcı-oturumları)
- [Sohbetler, Akış ve Dallandırma](#sohbetler-akış-ve-dallandırma)
- [Python Koleksiyon ve Zengin Mesaj Modelleri](#python-koleksiyon-ve-zengin-mesaj-modelleri)
- [Modeller ve Projeler](#modeller-ve-projeler)
- [Araçlar ve Derin Araştırma](#araçlar-ve-derin-araştırma)
- [Ses ve Konuşmayı Metne Çevirme](#ses-ve-konuşmayı-metne-çevirme)
- [Transport, WebSocket, Frame Çözücüler, LZ4 ve Sentinel](#transport-websocket-frame-çözücüler-lz4-ve-sentinel)
- [Hatalar ve Durum Kodları](#hatalar-ve-durum-kodları)

---

## Sürüm ve Çekirdek Çalışma Zamanı (`Runtime` / `CancelToken` / `Allocator`)

### 1. C (`include/webaiprovider/abi.h` & `webaiprovider.h`)

- **Sürüm:** `WP_VERSION_STRING` (`"3.2.4"`), `WP_ABI_VERSION_MAJOR` / `MINOR` / `PATCH`, `wp_abi_version() -> uint32_t`, `wp_version_string() -> const char*`
- **Görünüm ve Sahipli Tamponlar:** `wp_str_view_t`, `wp_bytes_view_t`, `wp_owned_str_t`, `wp_owned_bytes_t`, `wp_kv_t`, `wp_kv_list_t`, `wp_owned_kv_list_t`, `wp_owned_str_free()`, `wp_owned_bytes_free()`
- **Bellek Ayırıcı:** `wp_allocator_t` *(özel `alloc`, `realloc`, `free`, `userdata`)*
- **Runtime:** `wp_runtime_options_t`, `wp_runtime_options_init(&opts)`, `wp_runtime_create(&opts, &rt, &err)`, `wp_runtime_destroy(rt)`
- **İptal:** `wp_cancel_token_create(alloc, &tok, &err)`, `wp_cancel_token_create_child(parent, alloc, &child, &err)`, `wp_cancel_token_cancel(tok)`, `wp_cancel_token_is_cancelled(tok)`, `wp_cancel_token_destroy(tok)`
- **C++20 RAII (`include/webaiprovider/webaiprovider.hpp`):** `wp::Runtime`, `wp::CancelToken`, `wp::Account`, `wp::Client`, `wp::SseDecoder`, `wp::JspbDecoder`, `wp::Result<T>`, `wp::Error`

### 2. Python (`webai-provider`)

- **Yerel Hızlandırma Köprüsü:** `webaiprovider._native_bridge` (`has_native_core()`, `default_runtime()`, `webaiprovider._core`)
- **Zamanlama (`webaiprovider.core.timing`):** `SendTiming(provider_id="unknown")`, `use_send_timing(timing)`, `current_send_timing()`
- **İptal:** `MessageOperation.cancel()` / `AsyncMessageOperation.cancel()`

### 3. Rust (`webai-provider`)

- **Sürüm:** `abi_version() -> u32`, `version_string() -> &'static str`
- **Runtime:** `Runtime::new() -> Result<Self>`, `Runtime::with_worker_threads(worker_threads: u32) -> Result<Self>` *(`Clone + Send + Sync`)*
- **İptal:** `CancelToken::new()`, `child() -> Result<CancelToken>`, `cancel()`, `is_cancelled() -> bool`, `raw() -> *mut sys::wp_cancel_token_t` *(`Clone + Send + Sync`)*
- **Motordan Bağımsız Asenkron Yardımcı:** `spawn_c_task(cancel_on_drop: Option<CancelToken>, work) -> impl Future<Output = Result<T>> + Send + 'static`
- **Ham ABI modülü:** `webaiprovider::sys` *(tüm `wp_*` tipleri ve fonksiyonları)*

### 4. Node.js (`webai-provider`)

- **Sürüm:** `abiVersion(): number`, `versionString(): string`
- **Runtime:** `new Runtime(workerThreads?: number)`
- **İptal:** `new CancelToken()`, `.child(): CancelToken`, `.cancel(): void`, `.isCancelled(): boolean`

[Yukarı dön](#konu-dizini)

---

## Hesaplar, Çerezler ve Politikalar

### 1. C (`C99 ABI`)

- `wp_provider_type_t`: `WP_PROVIDER_UNKNOWN (0)`, `WP_PROVIDER_CHATGPT (1)`, `WP_PROVIDER_CLAUDE (2)`, `WP_PROVIDER_GEMINI (3)`, `WP_PROVIDER_GROK (4)`
- `wp_provider_type_parse(str, &out)` · `wp_provider_type_name(provider) -> wp_str_view_t`
- `wp_cookie_policy_get(provider, &wp_cookie_policy_info_t, &err)` · `wp_cookie_policy_validate(provider, &wp_kv_list_t, &err)`
- `wp_account_options_t` · `wp_account_options_init(&opts)` · `wp_account_create(rt, &opts, &acc, &err)` · `wp_account_destroy(acc)`
- İnceleme: `wp_account_provider`, `wp_account_id`, `wp_account_name`, `wp_account_session_fingerprint(acc, &wp_owned_str_t, &err)`

### 2. Python (`webai-provider`)

- `WebAIProviderType`: `CHATGPT = "chatgpt"`, `CLAUDE = "claude"`, `GEMINI = "gemini"`, `GROK = "grok"` (`WebAIProviderType.parse(value)`)
- `WebAIAccount(id, provider, credentials, capabilities=(), metadata={}, name=None, is_active=True)`:
  - `from_cookies(provider, cookies, *, id=None, name=None)`, `fingerprint_for(provider, data)`, `session_fingerprint()`, `same_session(other)`, `store()`
- `CredentialStore` *(Protocol)*, `FileCredentialStore(path)` *(maks. 1 MiB, atomik `0o600`)*, `MemoryCredentialStore(initial=None)`

### 3. Rust (`webai-provider`)

- `ProviderType`: `ChatGPT`, `Claude`, `Gemini`, `Grok` (`FromStr`, `as_str()`)
- `cookie_policy_info(provider)` · `cookie_policy_validate(provider, &[(&str, &str)])`
- `AccountOptions<'a> { id, name, is_active }`
- `Account::from_cookies`, `Account::with_options`, `.provider()`, `.id()`, `.name()`, `.session_fingerprint()`

### 4. Node.js (`webai-provider`)

- `ProviderType`: `Unknown`, `ChatGPT`, `Claude`, `Gemini`, `Grok`
- `cookiePolicyInfo(provider)` · `cookiePolicyValidate(provider, cookies)`
- `new Account(runtime, provider, cookies, options?)` · `.id` · `.provider` · `.sessionFingerprint()`

[Yukarı dön](#konu-dizini)

---

## Tarayıcı Yetkilendirme Eklentileri (`browser-auth`)

### 1. C (`include/webaiprovider/browser_auth.h`)

- `WP_BROWSER_AUTH_ABI_VERSION` (`1u`) · `wp_browser_auth_abi_version()`
- Yapılar: `wp_browser_profile_t`, `wp_browser_profile_list_t`, `wp_browser_cookie_entry_t`, `wp_browser_cookie_list_t`
- `wp_browser_list_profiles(browser, &out_profiles, &err)` · `wp_browser_profile_list_free(&list)`
- `wp_browser_extract_cookies(provider, browser, &out_cookies, &err)` · `wp_browser_extract_cookies_from_profile(provider, browser, profile_dir, &out_cookies, &err)`
- `wp_browser_cdp_extract_cookies(rt, provider, cdp_http_url, timeout_ms, cancel_token, alloc, &out_cookies, &err)`
- `wp_browser_login_interactive(...)` ve tek adımlı hesap yardımcıları `wp_browser_account_from_{browser,cdp,login}(...)`
- `wp_browser_cookie_list_free(&list)`

### 2. Python (`webai-provider` ve `webaiprovider-browser-auth`)

- `WebAIAccount.from_cookies(...)`, `from_browser(...)`, `from_cdp(...)`, `from_login(...)`, `from_store(...)`, `WebAIAccount.default_browser()`
- İsteğe bağlı eklenti (`webaiprovider_browser_auth`): `has_native_addon()`, `abi_version()`, `BrowserProfile`, `BrowserCookie`, `list_profiles()`, `extract_cookies()`, `extract_cookies_from_profile()`, `cdp_extract_cookies()`

### 3. Rust (`webai-provider-browser-auth`)

- **Senkron:** `abi_version()`, `BrowserProfile`, `BrowserCookie`, `list_profiles(...)`, `extract_cookies(...)`, `extract_cookies_from_profile(...)`, `cdp_extract_cookies(...)`, `login_interactive(...)`
- **Asenkron (motordan bağımsız):** `list_profiles_async(...)`, `extract_cookies_async(...)`, `extract_cookies_from_profile_async(...)`, `cdp_extract_cookies_async(...)`, `login_interactive_async(...)`
- **Tek Satır Uzantı Trait'leri (`use webaiprovider_browser_auth::prelude::*;`):** `Account` / `WebAIProvider<P>` / `AsyncWebAIProvider<P>` üzerinde `from_browser`, `from_cdp`, `from_login` (`_async` dahil), `default_browser` ile çekirdekte `from_shared_cookies` / `from_store` / `from_file`

### 4. Node.js (`@webai-provider/browser-auth`)

- `abiVersion()`, `BrowserProfile`, `BrowserCookie`, `listProfiles(browserSelector?): Promise`, `extractCookies(provider, browserSelector?, profileId?): Promise`, `extractCookiesFromProfile(provider, family, cookiesPath, keyFilePath?): Promise`, `cdpExtractCookies(provider, cdpHttpUrl, timeoutMs?): Promise`, `loginInteractive(provider, options?): Promise`
- **Tek Satır `webaiprovider` Yardımcıları:** `Account.from{Cookies,Store,Browser,Cdp,Login}`, `Account.defaultBrowser()`, `WebAIProvider.from{Store,Browser,Cdp,Login}`

[Yukarı dön](#konu-dizini)

---

## İstemci ve Sağlayıcı Oturumları

### 1. C (`C99 ABI`)

- `wp_client_options_t`, `wp_client_options_init`, `wp_client_create`, `wp_client_open`, `wp_client_close`, `wp_client_destroy`
- `wp_client_lifecycle_state`, `wp_client_provider`, `wp_client_capabilities`, `wp_client_has_capability`, `wp_lifecycle_state_name`, `wp_capability_name`

### 2. Python (`webai-provider`)

| Senkron / Asenkron Sınıf Çifti | Sağlayıcı | Ek Parametreler |
| --- | --- | --- |
| `WebAIProvider` / `AsyncWebAIProvider` | Otomatik yönlendirme | `(account, *, type=None, transport=None)` |
| `ChatGPTWebAIProvider` / `AsyncChatGPTWebAIProvider` | ChatGPT | `session=None`, `client_factory=None` |
| `ClaudeWebAIProvider` / `AsyncClaudeWebAIProvider` | Claude | Yalnızca temel seçenekler |
| `GeminiWebAIProvider` / `AsyncGeminiWebAIProvider` | Gemini | `client_factory=None`, `notebooks=None` |
| `GrokWebAIProvider` / `AsyncGrokWebAIProvider` | Grok | `client_factory=None` |

- **Ortak Kurucu Parametreleri:** `(account, *, type=None, transport=None)`.
- **Sağlayıcıya Özel Ek Kurucu Parametreleri:**
  - `ChatGPT*`: `session: BrowserSession | None = None`, `client_factory=None`
  - `Gemini*`: `client_factory=None`, `notebooks: GeminiNotebooks | AsyncGeminiNotebooks | None = None`
  - `Grok*`: `client_factory=None`

- Özellikler ve Metotlar: `id`, `type`, `account_id`, `provider`, `account`, `capabilities`, `opened`, `closing`, `closed`, `lifecycle_state`, `chats`, `projects`, `models`, `audio`, `events`, `hooks`, `transport`; `open()`, `close()`, `ask()`, `authenticate()`, `session_status()`, `forget_session()`, `attachment_policy()`, `upload_file()`, `conversation_attachment_count()`, `project_options()`, `update_project()`.

### 3. Rust (`webai-provider`)

- **Senkron (`WebAIProvider<P>` — `Send + Sync`):** `ProviderOptions`, `WebAIProvider::create`, `ChatGPTWebAIProvider` / `ClaudeWebAIProvider` / `GeminiWebAIProvider` / `GrokWebAIProvider`, `open()`, `close()`, `lifecycle_state()`, `provider()`, `capability_mask()`, `has_capability(Capability)`, `.chats()`, `.models()`, `.projects()`, `.audio()`, `.research()`
- **Asenkron (`AsyncWebAIProvider<P>` — `Clone + Send + Sync + 'static`, motordan bağımsız A2 reaktörü):** `AsyncWebAIProvider::create`, `AsyncChatGPTWebAIProvider` / `AsyncClaudeWebAIProvider` / `AsyncGeminiWebAIProvider` / `AsyncGrokWebAIProvider`, `open().await`, `close().await`, `.chats()`, `.models()`, `.projects()`, `.audio()`, `.research()`

### 4. Node.js (`webai-provider`)

- `WebAIProvider.create(provider, cookies, options?)` / `WebAIProvider.open(...)` / `ChatGPTWebAIProvider` / `ClaudeWebAIProvider` / `GeminiWebAIProvider` / `GrokWebAIProvider` (public `Client` kaldırıldı), `await provider.open()`, `await provider.close()`, `lifecycleState()`, `provider()`, `hasCapability(cap)`, `.chats`, `.models`, `.projects`, `.audio` (`inspect()` dahil), `.research`

### Ortak Numaralandırmalar (`Capability` ve `LifecycleState`)

- **`LifecycleState`:** `Created (0)`, `Opening (1)`, `Open (2)`, `OpenFailed (3)`, `Closing (4)`, `Closed (5)`, `CloseFailed (6)`
- **`Capability`:** `Chat (1)`, `Temporary (2)`, `History (3)`, `Rename (4)`, `Delete (5)`, `Auth (6)`, `Attachments (7)`, `Resources (8)`, `Projects (9)`, `ProjectCreate (10)`, `ProjectUpdate (11)`, `ProjectDelete (12)`, `ProjectMembership (13)`, `Models (14)`, `Effort (15)`, `MessageEdit (16)`, `MessageRetry (17)`, `ChatBranch (18)`, `WebSearch (19)`, `ImageGeneration (20)`, `DeepResearch (21)`, `Transcribe (22)`

[Yukarı dön](#konu-dizini)

---

## Sohbetler, Akış ve Dallandırma

- **C (`C99 ABI`):** `wp_chat_send_options_t` (`attachments`, `attachment_count`, `project_id`, `tool_timeout_ms`, `action`, `target_message_id`), `wp_account_verify`, `wp_chats_{send_stream,prepare,list_page,get,rename,delete,branch,move_to_project,download_resource}`, `wp_stream_event_t`, `wp_timing_snapshot_t`
- **Python (`webai-provider`):** `ChatsCollection` / `AsyncChatsCollection` (`create`, `get`, `get_with_responses`, `list`, `update`, `delete`, `first`, `last`, `single`, `find`, `search`), `Chat` / `AsyncChat` (`ask`, `stream`, `prepare`, `get`, `rename`, `delete`, `download`, `branch`, `move_to`), `MessageOperation` / `AsyncMessageOperation`, `OperationHooks`, `EventBus` / `AsyncEventBus`
- **Rust (`webai-provider`):**
  - Senkron: `WebAIProvider::from_cookies`, `verify_account`, `ChatSendOptions`, `provider.chats()` (`prepare`, `send`, `send_stream`, `list_page`, `list_chats`, `get`, `rename`, `delete`, `branch`, `move_to_project`, `download_resource`), `AttachmentInput`, `Response`, `StreamEvent`, `StreamEventKind`, `OperationState`, `TimingSnapshot`
  - Asenkron (A2 reaktörü): `AsyncWebAIProvider::from_cookies`, `verify_account().await`, `async_provider.chats()` (`stream` → `AsyncMessageOperation`, `prepare`, `send_stream`, `list_page`, `list_chats`, `get`, `rename`, `delete`, `branch`, `move_to_project`, `download_resource`)
- **Node.js (`webai-provider`):** `WebAIProvider` (`verifyAccount`, `chats.{send,stream,edit,retry,chat,prepare,get,list,rename,delete,branch,moveToProject,download}`, `attachments`, `projectId`, `toolTimeoutMs`, `AbortSignal`), `client.chats`, `StreamEventKind`, `OperationState`, `TimingSnapshot`

[Yukarı dön](#konu-dizini)

---

## Paylaşılan mesaj işlemleri ve koleksiyonlar

Örnekler açık bir istemci veya sağlayıcı kullanır. İlk kullanımda tek bir gönderim yapılır. Bir metin ya da düşünce parçası değiştiğinde diğer parçalar korunur. Aynı kanaldaki boş olmayan parçalar ilk görülme sırasıyla ve satır sonuyla birleştirilir.

```rust
use webaiprovider::{AsyncWebAIProvider, Result, StreamEventKind, WebAIProvider};

fn blocking(client: &Client) -> Result<()> {
    let chat = client.chats().chat("chat-id");
    let op = chat.send("Summarize").operation()?;
    let response = op.stream(|event| println!("{:?}", event.kind))?;
    assert!(std::sync::Arc::ptr_eq(&response, &op.wait()?));
    Ok(())
}

async fn asynchronous(client: &AsyncWebAIProvider) -> Result<()> {
    let project = client.projects().project("project-id");
    let op = project.ask("Summarize")?;
    let first = op.wait_for_timeout(
        StreamEventKind::OutputDelta, std::time::Duration::from_secs(30)
    ).await?;
    let response = op.wait().await?;
    println!("{first:?} {}", response.text);
    Ok(())
}
```

```js
async function summarize(provider) {
  const chat = await provider.chats.find("Notes", { exact: true, limit: 1 });
  if (!chat) return null;
  const operation = chat.ask("Summarize").addHook({
    onFinally(state) { console.log(state); }
  });
  try {
    for await (const event of operation) console.log(event.kind);
    return await operation.wait();
  } finally {
    operation.cancel();
  }
}
```

- Rust'ta `chat.ask(text)?` ve `chat.send(text).operation()?` aynı işlem türünü döndürür. Senkron `stream` ilk çağrıyı yapan iş parçacığında çalışır. Asenkron kullanımda `stream().next().await`, `wait_for(kind).await` ve `wait().await` aynı gönderimi paylaşır. `chat.responses()?` ile alınan geçmişte `messages` her iki rolü, `list()` yalnızca asistan yanıtlarını içerir. `get(id)` ile seçilen mesajı `edit` veya `retry` ile kullanabilirsiniz.
- Node.js'te `chat.ask(text)` veya `chat.responses.create(text)` ile başlayan işlemde `waitFor(kind, { after, timeoutMs, signal })` belirli bir olayı bekler. `after` sıfır tabanlıdır ve belirtilen olay atlanır. `chat.messages` mevcut geçmişi, `chat.responses.history()` güncel uzak geçmişi getirir. `responses.list()` yerel yanıtları verir. `delete(message)` gönderilmemiş taslağı siler ve `clear()` biten işlemleri yerel geçmişten kaldırır.
- Rust'ta `client.chats().list(100)?` ve `client.projects().list(100)?` belirtilen sınıra kadar sayfaları izler. `client.projects().project(id)` ile sohbetlere ve eklere ulaşabilirsiniz. Node.js'te `provider.chats`, `provider.projects` ve `project.chats` için `list()` tek sayfa döndürür. `iterate`, `all`, `first`, `last`, `single`, `find` ve `search` sayfaları izler. Varsayılan sınır 50 sonuçtur.
- Asenkron bir bekleyiciden ayrılmak diğerlerini durdurmaz. Gönderimi durdurmak için `cancel()` çağırın. Son Rust asenkron işlem tanıtıcısı bırakıldığında veya Node.js sağlayıcısı kapandığında devam eden işlemler iptal edilir. Olaylar yeniden okunmak üzere bellekte tutulur.

Sıralı metin, düşünce ve araç parçalarına Rust'ta `response.parts()`, Node.js'te `response.parts` üzerinden erişebilirsiniz. Rust'ta `response.retry(&chat)?` ve `response.branch(&chat)?` sohbet tanıtıcısını alır. Node.js'te sohbet kimliği varsa `response.retry()` ve `response.branch()` doğrudan kullanılabilir.

### Kancalar, zaman aşımı ve akış

İlk beklemeden önce Rust'ta `OperationHook` uygulayan bir nesneyi `op.add_hook(hook)?` ile ekleyin. Node.js'te `op.addHook({ before, onEvent, onSuccess, onError, onCancelled, onFinally })` asenkron işlevleri sırayla bekler. Rust geri çağrıları gönderimi yapan iş parçacığında çalışır. `before` hatası gönderimi önler. Sonraki hatalar `hook_errors()` veya `hookErrors` ile okunabilir. İşlem kendi geri çağrısından beklenemez.

Rust'ta `op.wait_for(scope, kind, timeout)` ödünç alınan istemciyi korumak için `std::thread::scope` içinde bir iş parçacığı başlatır. Zaman aşımı yalnızca o beklemeyi bitirir. Kapsamdan çıkış gönderimin bitmesini bekler. Gönderimi bırakacaksanız `op.cancel()` çağırın. Asenkron karşılığı `op.wait_for_timeout(kind, duration).await` kullanır. Bu bekleyici tamamlanana veya bırakılana kadar bir iş parçacığı kullanır.

Asenkron Rust'ta `send(text).stream_bounded(nonzero_capacity)` okunmamış olay sayısını sınırlar. Kuyruk dolduğunda üretici bekler. Akışı okuyun, iptal edin veya bırakın. Mevcut `stream()` sınırsızdır. Node 3.2.0 sohbet ve toplu ses çözümleme akışlarında yerel ve JavaScript kuyruklarının toplamı 64 okunmamış olaya ulaştığında üretici bekler. Her 16 okumada 16 yer açılır. Bekleyen üretici libuv iş parçacığı havuzunu meşgul etmez.

### Koleksiyonlar, dosyalar ve araştırma

- Rust `chats().list_with_projects(limit)` sayfaları sırayla okur. Node.js `chats.allWithProjects({ limit, projectLimit, pageSize, concurrency, signal })` aynı anda en çok dört proje listesi işler. Üst düzey sıra korunur ve aynı kimliğe ait proje bilgileri birleştirilir. Varsayılan proje sınırı `max(4, limit)` olur. Tekrarlanan imleç veya 500 sayfanın aşılması hata verir. Başlamış yerel liste çağrısı tamamlanır.
- Rust'ta `source_details()` ve `artifact_details()`, Node.js'te `sourceDetails` ve `artifactDetails` olaylardan ayrıntıları çıkarır. `read_bytes()` ve `read_text()` ya da `readBytes()` ve `readText()` yalnızca satır içi içeriği okur. `save(path)` mevcut dosyaların üzerine yazmaz. Uzak dosyalar ayrıca indirilir.
- `response.research_session()` veya `response.research` araştırma durumunu verir. Rust'ta `research().wait(session, interval, timeout, token)`, Node.js'te `research.wait(session, { intervalMs, timeoutMs, signal })` yalnızca planlanan veya çalışan oturumu sorgular. Onay beklenirken, duraklatıldığında veya son durumda bekleme biter. Onay ve uzaktan iptal ayrı çağrılardır. Rust süreyi istekler arasında denetler. Node.js süre dolduğunda aktif isteğe iptal sinyali gönderir.

### Yerel sorgular ve satır içi başvurular

Node'da `chat.responses`, tamamlanan yerel yanıtları metin veya ileti kimliğine göre arar. `list({ predicate, limit })`, `get(id)`, `first`, `last`, `single`, `find` ve `search` kullanılabilir. Uzaktaki iletiler için ayrıca `history()` çağırın. Yanıt, sohbet ve proje aramalarında `exact`, `startsWith` ve `endsWith` seçeneklerinden en fazla birini seçin. `find` için `last` sorgu sınırı içindeki son eşleşmeyi getirir. `single` birden fazla eşleşmede hata verir. Rust'ta `Responses::search` asistan iletilerini geçmiş sırasıyla döndürür. `single(predicate)` birden fazla eşleşmede hata verir. Unicode küçük harf dönüşümü bazı dillerde Python'un `casefold` sonucundan farklı olabilir.

```rust
use webaiprovider::{MatchMode, Responses};

fn recent(history: &Responses) -> Option<&str> {
    history.search("report", MatchMode::StartsWith)
        .next_back().map(|message| message.text.as_str())
}
```

```js
function recent(chat) {
  return chat.responses.find("report", { startsWith: true, last: true });
}
```

Python'un genel kaynak okuyucusu yapılandırılmış atıfları işler. Markdown dosyaları için açık bir kural gerekir. Rust ve Node ayrıca birleştirilmiş son metindeki satır içi bağlantıları ve görselleri tarar. Önce yapılandırılmış kayıtlar, sonra metindeki benzersiz bağlantılar sırasıyla gelir. İç içe etiketler, kaçış karakterleri, dengeli parantezler, açılı ayraçlar içindeki boşluksuz hedefler ve isteğe bağlı başlıklar desteklenir. Tek satırlık kod parçaları ve çitle çevrili kod blokları atlanır. Başvuru tanımları, çok satırlı bağlantılar ve HTML çözümlenmez. Hedeflerde en çok 16 iç içe parantez desteklenir. Etiketler temizlenir ve 200 karakterle sınırlanır. Boş etiketlerde adres veya kodlaması çözülmüş sandbox dosya adı kullanılır. Bağlantılar açılmaz.

### 3.2.0 geçişi ve kapsamı

Node eklentisini aynı sürümdeki çekirdekle yeniden derleyin. C ABI sürümü 1.0.0 olarak kaldı. Mevcut doğrudan gönderimlerin dönüş tipleri değişmedi. İlk kullanımda gönderim için `ask` kullanın. Akış sınırı **olay sayısına** uygulanır. Tek bir büyük olay yine çok bellek kullanabilir. Node her sınırlı akış için bir yerel iş parçacığı kullanır. Akışı tüketin veya `return()`, iptal sinyali ya da istemciyi kapatma yoluyla sonlandırın. Geri çağrılı gönderimler ayrı çalışır. Canlı `audio.openStream()` girdinin tamamının olaylar okunmadan yazılmasına izin verir. `finish()` bekleyen yazıcının kilitlenmesini önlemek için varsayılan kuyruk sınırsızdır. Canlı olayları yazma sırasında eşzamanlı tüketin. Ses verisi zaten hazırsa sınırlı akış için `provider.audio.transcribeStream()` kullanın. Paylaşılan işlemler yeniden okuma için geçmişi saklar.

Node tarafında sağlayıcı ve sohbet kancaları işlem kancalarından önce çalışır. Her kayıt bir abonelikten çıkış işlevi döndürür. Rust işlem oluşturulurken istemci kancalarının o anki listesini alır. Kaydın geçerli kalması için dönen nesneyi saklayın. Asenkron istemcide aynı kayıt için `async_client.sync_client()` kullanın. Olay dinleyicileri doğrudan gönderimleri de görür. Yaşam döngüsü kancaları ilk kullanımda başlayan işlemlerde çalışır.

```js
async function preparedReply(provider) {
  const off = provider.addHook({
    before(message, ctx) { ctx.prompt = message.text.trim(); }
  });
  const logPart = event => console.log(event.partId);
  provider.on("output.delta", logPart);
  try {
    return await provider.chats.ask(" Özet ").wait();
  } finally {
    provider.off("output.delta", logPart);
    off();
  }
}
```

```rust
use webaiprovider::{Client, OperationContext, OperationHook, Result};

struct Prepare;
impl OperationHook for Prepare {
    fn before_send(&self, ctx: &mut OperationContext) -> Result<()> {
        ctx.prompt = ctx.prompt.trim().to_owned();
        Ok(())
    }
}

fn prepared_reply(client: &Client) -> Result<()> {
    let _hook = client.add_hook(Prepare);
    let _events = client.on_event(|ev| println!("{:?}", ev.kind));
    let op = client.chats().ask(" Özet ")?;
    println!("{}", op.wait()?.text);
    Ok(())
}
```

| Özellik | Kapsam |
| --- | --- |
| Değiştirilebilir istek | İki SDK da kancaların düzenlediği metni, modeli ve çaba düzeyini gönderir. Özel üstveri yerelde kalır. Bağlam hesap bilgisi içermez. Rust'ta hazırlanan istek `op.context()` ile okunur. |
| Geçmiş ve projeler | Etkin konuşma dalı, düz mesajlar, analiz ve sonuç kanallı iç içe diziler, satır biçiminde sayfalar ve dosya bilgileri desteklenir. `project.resources` ve `ProjectInfo::resources()` belge ve dosyaları kimliğe göre birleştirir. Node'da `project.refresh()` veriyi yeniler. Tanınmayan biçimler için ham sonuç kullanılabilir. |
| Atıflar ve dosyalar | İç içe atıflar, dosya kimlikleri ve basit satır içi Markdown bağlantıları desteklenir. HTTP(S) bağlantıları kaynak, `sandbox:/mnt/data/` başvuruları dosya olarak gösterilir. Ayrıntı listeleri en fazla 128 öğe döndürür. Üstveri taraması sınırlıdır ve ham olaylar korunur. Bağlantıları kullanmadan önce doğrulayın. SDK otomatik indirme yapmaz. |
| Kaynak olayları | İki SDK da başarılı işlemler için `chat.prepared`, `chat.updated`, `chat.deleted`, `chat.branched`, `chat.moved`, `project.created`, `project.updated`, `project.deleted`, `project.attachment.added` ve `project.attachment.removed` olaylarını yayımlar. Gönderimler ayrıca `chat.send.started` ve bir son durum olayı üretir. |
| Genel dosya başvuruları | `response.fileReferences` ve `response.file_references()` iç içe olay üstverisinde HTTP(S) adresi, ileti kimliği, ad, ortam türü ve bayt sayısını arar. Yinelenen adresleri eler. Sınırlar 7 derinlik düzeyi, 2.048 düğüm ve 128 dosyadır. Sağlayıcıya özgü çözümleyiciler ve tam Markdown ayrıştırması bu görünümün kapsamı dışındadır. |

### Kaynağa göre abonelikler ve çift yönlü ses

Node abonelikten çıkış işlevi döndürür. Rust'ta dönen nesneyi abonelik süresince saklayın. İki SDK da özel koşulları ve uygulama olayları için `publish` çağrısını destekler. Kaynak kimliği sohbeti veya projeyi belirtir. İlişkili kimlik yeni dalı, hedef projeyi veya dosyayı gösterir. Koşullar kısa ve eşzamanlı olmalıdır. Node dinleyicileri sırayla çağırır, dönen Promise nesnelerini beklemez. Hatalar için filtreye `onError` ekleyebilirsiniz. Rust gönderim başlarken akış dinleyicilerinin listesini alır, dinleyici paniklerini yalıtır ve gönderici iş parçacığında çalışır. Bu iş parçacığını bekletmeyin. Olaylar SDK'nın yaptığı işlemlerle sınırlıdır. Başka istemcilerin uzaktan yaptığı değişiklikler gözlenmez.

Node hazırlık kancası `{ ...ctx, prompt: "yeni" }` veya bu değeri döndüren bir Promise döndürebilir. Rust kancasında `*ctx = OperationContext { prompt: "yeni".into(), ..Default::default() }` kullanabilirsiniz. Sonraki kancalar yeni değerleri görür. Sohbet ve iptal belirteci ilk işleme bağlı kalır.

Çift yönlü sesin varsayılan modu `finish()` sonrasında okuma için olayları saklar. Hemen tüketmek için `delivery: "callback"` ve eşzamanlı bir işleyici seçin. SDK 64 olaylık yerel kuyruktan aktardığı her olayı işleyici dönünce bırakır. Bu modda JS tekrar kuyruğu ve ek okuyucu iş parçacığı yoktur. Yineleyici kullanımı açıkça hata verir. Her yazmanın tamamlanmasını bekleyin. `finish()` kabul edilen olayların teslimini bekler. İşleyici hata fırlatır veya Promise döndürürse alt belirteç iptal edilir ve hata yazma ya da bitirme sırasında iletilir. Açık iptal öncesi kabul edilen olaylar teslim edilebilir. Olay boyutu ve işleyicinin sakladığı veriler uygulamanın sorumluluğundadır.

```js
async function transcribe(provider, chunks, consumeNow) {
  const stream = await provider.audio.openStream({}, {
    delivery: "callback",
    onEvent(event) { consumeNow(event.text); }
  });
  try {
    for await (const chunk of chunks) await stream.push(chunk);
    return await stream.finish();
  } finally {
    await stream[Symbol.asyncDispose]();
  }
}

function watchProject(provider, projectId) {
  return provider.events.subscribe({
    resourceId: projectId,
    predicate: ev => ev.name.startsWith("project.")
  }, ev => console.log(ev.name, ev.relatedId));
}
```

```rust
use webaiprovider::{Client, Subscription};

fn watch_project(client: &Client, id: String) -> Subscription {
    client.events().subscribe(
        move |ev| ev.resource_id == id && ev.name.starts_with("project."),
        |ev| println!("{} {:?}", ev.name, ev.related_id)
    )
}
```

## Python Koleksiyon ve Zengin Mesaj Modelleri

- **Ortak Sorgu Metotları:** `list`, `get`, `first`, `last`, `single`, `find`, `search`
- **`Attachment` & `Attachments`:** `from_path`, `from_bytes`, `from_text`, `read_bytes`; `create`, `update`, `delete`, `total_size`
- **`Message` & `Response`:** `parts` (`ThinkingPart`, `ToolPart`, `TextPart`), `sources` (`Source`), `artifacts` (`Artifact`: `read_bytes()`, `read_text()`, `save()`), `research`, `timing` (`TimingMetrics`), `retry()`, `branch()`, `start_research()`, `pause_research()`, `cancel_research()`, `wait_research()`
- **`ResponsesCollection` / `AsyncResponsesCollection`:** `create`, `edit`, `update`, `retry`, `list(limit=50, fresh=False)`, `delete`

[Yukarı dön](#konu-dizini)

---

## Modeller ve Projeler

- **C (`C99 ABI`):** `wp_models_list`, `wp_projects_{list_page,list_chats,options,get,create,update,delete}`, `wp_projects_attachments_{list,upload,delete}`
- **Python (`webai-provider`):** `Models`, `ModelsCollection` (`ttl = 300.0`), `ModelRef`, `EffortRef`, `ModelSelection`, statik kataloglar (`ChatGPTModels`, `ClaudeModels`, `GeminiModels`, `GrokModels`), `ProjectsCollection` (`create`, `update`, `delete`, `options`), `Project` (`instruction`, `chats`, `attachments`)
- **Rust (`webai-provider`):** `models().{list,catalog,find}`, `projects().{list_page,list_projects,list_chats,options,get,create,update,delete,list_attachments,upload_attachment,delete_attachment}`, `ProjectOptions`, `ProjectInfo`, `AttachmentInfo`
- **Node.js (`webai-provider`):** `provider.models.{catalog,list,find}`, `provider.projects.{list,listChats,options,get,create,update,delete,listAttachments,uploadAttachment,deleteAttachment}` (`Project`, `ModelCatalog`)

[Yukarı dön](#konu-dizini)

---

## Araçlar ve Derin Araştırma

- **C (`C99 ABI`):** `wp_tool_kind_t` (`WP_TOOL_NONE`, `WP_TOOL_WEB_SEARCH`, `WP_TOOL_IMAGE_GENERATION`, `WP_TOOL_DEEP_RESEARCH`), `wp_research_status_t`, `wp_research_{start,approve,poll,cancel}`
- **Python (`webai-provider`):** `WebSearchTool`, `ImageGenerationTool`, `DeepResearchTool`, `GeminiDeepResearchTool`, `DeepResearchSources`, `ResearchStatus`, `ResearchPlan`, `ResearchState`, `ResearchPlanReady`, `ResearchProgressEvent`
- **Rust (`webai-provider`):** `ToolKind`, `ResearchStatus`, `ResearchSession`, `research().{start,approve,poll,cancel}` (senkron & asenkron)
- **Node.js (`webai-provider`):** `ToolKind`, `ResearchStatus`, `provider.research.{start,approve,poll,cancel}`

[Yukarı dön](#konu-dizini)

---

## Ses ve Konuşmayı Metne Çevirme

- **C (`C99 ABI`):** `wp_audio_format_t`, `wp_transcription_event_kind_t`, `wp_audio_config_t`, `wp_transcription_event_t`, `wp_audio_{limits,open_stream,stream_push,stream_finish,stream_cancel,stream_destroy,transcribe,transcribe_stream}`
- **Python (`webai-provider`):** `provider.audio` (`limits`, `inspect`, `validate`, `transcribe`, `transcribe_stream`, `session`), `AudioFormat`, `AudioSource`, `AudioLimits`, `AudioInfo`, `TranscriptionEvent`, `TranscriptionEventType`, `TranscriptionResult`, `TranscriptionSession`, `AsyncTranscriptionSession`
- **Rust (`webai-provider`):** `AudioFormat`, `AudioConfig`, `AudioLimits`, `TranscriptionEventKind`, `TranscriptionEvent`, `TranscriptionResult`, `AudioStream`, `AsyncAudioStream`, `audio().{limits,limits_info,open_stream,transcribe,transcribe_stream}`
- **Node.js (`webai-provider`):** `AudioFormat`, `TranscriptionEventKind`, `AudioStream`, `provider.audio.{limits,openStream,transcribe,transcribeStream}`

[Yukarı dön](#konu-dizini)

---

## Transport, WebSocket, Frame Çözücüler, LZ4 ve Sentinel

- **C (`include/webaiprovider/transport.h` & `webaiprovider.h`):**
  - Transport & VTable: `wp_transport_config_t`, `wp_http_request_t`, `wp_http_response_t`, `wp_http_head_t`, `wp_transport_vtable_t`, `wp_transport_create`, `wp_transport_origin`, `wp_transport_send`, `wp_transport_stream`, `wp_transport_record_rate_limit`, `wp_transport_destroy`
  - WebSocket: `wp_ws_frame_flags_t`, `wp_ws_connect`, `wp_ws_send`, `wp_ws_recv`, `wp_ws_close`, `wp_ws_destroy`
  - Çözücüler, LZ4 ve Sentinel: `wp_sse_decoder_{create,feed,destroy}`, `wp_jspb_decoder_{create,feed,destroy}`, `wp_lz4_{compress,decompress}`, `wp_retry_after_parse`, `wp_sentinel_runtime_{create,destroy,prepare_turn,build_requirement_token,solve_challenge,clear}`, `wp_sentinel_fnv1a_utf8`, `wp_sentinel_solve_pow`, `wp_sentinel_pow_result_free`
- **Python:** `TransportConfig`, `HTTPTransport`, `AsyncHTTPTransport`, `HttpSession`, `AsyncHttpSession`, `Transport`, `AsyncTransport`, `DownloadSource`, `parse_retry_after`, `SSEFrameDecoder`, `SSEFrame`, `JSPBFrameDecoder`, `_core.SentinelRuntime`
- **Rust:** `SseDecoder` (`Send`), `SseFrame`, `JspbDecoder` (`Send`), `SentinelRuntime`, `lz4_compress`, `lz4_decompress`, `parse_retry_after_ms`, `sentinel_fnv1a_utf8`
- **Node.js:** `SseDecoder`, `JspbDecoder`, `SentinelRuntime`, `lz4Compress`, `lz4Decompress`, `parseRetryAfterMs`, `sentinelFnv1aUtf8`

[Yukarı dön](#konu-dizini)

---

## Hatalar ve Durum Kodları

- **C (`include/webaiprovider/errors.h`):** `wp_status_t` (`WP_OK = 0`, çekirdek `1..9`, ağ/akış `100..105`, kimlik/kota `200..205`, içerik/ses `300..302`, profil `400..409`), `wp_tristate_t`, `wp_error_t`, `wp_error_init()`, `wp_error_reset()`, `wp_status_code_name()`
- **Python (`webaiprovider.errors` ve sağlayıcı modülleri):** `WebAIProviderError`, `RequestNotSentError`, `StreamError`, `FrameDecodeError`, `AuthenticationError`, `AccountPaused`, `FeatureUnavailable`, `RateLimited`, `ChatRateLimit`, `PromptTooLong`, `CompatibilityError`, `RemoteNotFound`, `AmbiguousMatchError`, `UnsupportedOperationError`, `OperationCancelledError`, `ConfigurationError`, `ContentError`, `AudioValidationError`, `TranscriptionError`, `ProfileError` alt sınıfları ve sağlayıcı özel alt sınıfları (`ChatGPTError`, `ClaudeError`, `GeminiError` vb.)
- **Rust (`webaiprovider::error`):** `WebAIError` (`status`, `kind: ErrorKind`, `code`, `provider`, `http_status`, `retry_after_ms`, `.retry_after()`, `message_submitted`, `capability`, `fatal`, `message`)
- **Node.js (`webai-provider`):** `"webai-provider"` paketinden doğrudan dışa aktarılan `WebAIProviderError` ve tüm 29 tipli alt sınıfı (`RateLimited.retryAfter`, `FeatureUnavailable.capability`, `Profile*Error`)

[Yukarı dön](#konu-dizini)

---

[← Önceki: 07 · Ses ve Konuşmayı Metne Çevirme](audio-and-transcription.md) · [Belge Haritası](README.md) · [Sonraki: 09 · Yerel Çekirdek Mimarisi →](native-core.md)
