[← Belge Haritası](README.md) · [Sonraki: 02 · Sohbetler, Yanıtlar ve Akış →](chats-and-streaming.md)

# 01 · Kurulum, Hesap Oluşturma ve İlk Mesaj

Bu rehber **WebAI Provider (`v3.1.0`)** altyapısını **C**, **Python**, **Rust** ve **Node.js** üzerinde kurup derlemeyi, isteğe bağlı `browser-auth` eklentileriyle masaüstü tarayıcılardan çerez okumayı veya kendi çerezlerini yüklemeyi, oturum açmayı ve ilk mesajı göndermeyi adım adım anlatır.

---

## Konu Dizini

- [Derleme ve Kurulum](#derleme-ve-kurulum)
  - [C (`C99 ABI` / `C++20` — CMake)](#c-c99-abi--c20--cmake)
  - [Python (`webai-provider` ve `webaiprovider-browser-auth`)](#python-webai-provider-ve-webaiprovider-browser-auth)
  - [Rust (`webai-provider` ve `webai-provider-browser-auth`)](#rust-webai-provider-ve-webai-provider-browser-auth)
  - [Node.js (`webai-provider` ve `@webai-provider/browser-auth`)](#nodejs-webai-provider-ve-webai-providerbrowser-auth)
- [Hızlı Başlangıç: 4 Dilde İlk İstem](#hızlı-başlangıç-4-dilde-ilk-istem)
- [Temel Yaşam Döngüsü Kavramları (`Runtime`, `Account`, `Client`)](#temel-yaşam-döngüsü-kavramları-runtime-account-client)
- [Tarayıcıdan Çerez Okuma (`browser-auth` Eklentileri)](#tarayıcıdan-çerez-okuma-browser-auth-eklentileri)
  - [Desteklenen Tarayıcılar ve İşletim Sistemi Notları](#desteklenen-tarayıcılar-ve-işletim-sistemi-notları)
  - [Profiller ve Çevrimdışı Çerez Okuma](#profiller-ve-çevrimdışı-çerez-okuma)
  - [Canlı CDP Çerez Okuma ve Etkileşimli Giriş](#canlı-cdp-çerez-okuma-ve-etkileşimli-giriş)
- [Doğrudan Çerezler, Politikalar ve Kimlik Depoları](#doğrudan-çerezler-politikalar-ve-kimlik-depoları)
  - [Çerez Doğrulama ve Gerekli Anahtarlar](#çerez-doğrulama-ve-gerekli-anahtarlar)
  - [Python `CredentialStore` (`FileCredentialStore` / `MemoryCredentialStore`)](#python-credentialstore-filecredentialstore--memorycredentialstore)
- [Oturum Durumu ve Doğrulama (`session_status`, `authenticate`, `forget_session`)](#oturum-durumu-ve-doğrulama-session_status-authenticate-forget_session)

---

## Derleme ve Kurulum

### C (`C99 ABI` / `C++20` — CMake)

`libwebaiprovider` (paylaşımlı ve statik) derlemesi için **C99 + C++20 derleyici**, **CMake ≥ 3.22**, **Ninja**, **libcurl**, **OpenSSL** (veya `-DWP_TLS_BACKEND=boringssl`), **liblz4** ve **yyjson** (ayrıca `WP_BUILD_ADDONS=ON` ise **sqlite3**) gerekir:

```bash
# Release paylaşımlı/statik kütüphaneleri, eklentileri ve testleri derle
cmake --preset release
cmake --build --preset release

# Yerel C/C++ test paketini çalıştır
ctest --preset release --output-on-failure

# Masaüstü SQLite ve browser-auth olmadan mobil / gömülü derleme:
cmake -B build/mobile -DWP_BUILD_ADDONS=OFF -DWP_BUILD_BENCHMARKS=OFF -DWP_BUILD_TESTS=OFF
```

Uygulamanı `libwebaiprovider` (`include/webaiprovider/webaiprovider.h` veya header-only C++20 `webaiprovider.hpp`) ve isteğe bağlı `libwebaiprovider_browser_auth` (`include/webaiprovider/browser_auth.h`) ile bağla. Çapraz derleme için `cmake/toolchains/android-ndk.cmake` ve `cmake/toolchains/ios.cmake` hazır tanımlıdır.

### Python (`webai-provider` ve `webaiprovider-browser-auth`)

**Python 3.10+** gerekir. PyPI veya kaynak dizinden kurulum, C derleyici mevcutsa isteğe bağlı `webaiprovider._core` ve Sentinel C99 hızlandırma eklentilerini otomatik derler; yoksa saf Python yoluna sorunsuz düşer:

```bash
# Ana Python paketi (asenkron + senkron yüksek seviye SDK)
python -m pip install webai-provider

# İsteğe bağlı yerel masaüstü tarayıcı profili ve SQLite/CDP çerez eklentisi
python -m pip install "webai-provider[browser-auth]"

# Depo kökünden geliştirme kurulumu
python -m pip install -e '.[dev]'
```

İsteğe bağlı masaüstü eklentisini derlemeden önce CMake’in `release` yapılandırmasını `WP_BUILD_ADDONS=ON` ile derleyin. Depo dışında derleme yapıyorsanız `WP_CORE_LIB_DIR` ile iki statik kütüphanenin bulunduğu dizini belirtin.

Kurulu sürümü `python -m pip show webai-provider` ile doğrulayabilirsin.

### Rust (`webai-provider` ve `webai-provider-browser-auth`)

`Cargo.toml` içinde gömülü `webaiprovider::sys` FFI katmanını da barındıran tek `webai-provider` crate’ini (`use webaiprovider::*`) ve isteğe bağlı `webai-provider-browser-auth` eklentisini ekle:

```toml
[dependencies]
webaiprovider = { package = "webai-provider", path = "bindings/rust/webaiprovider" }
# İsteğe bağlı masaüstü tarayıcı çerez eklentisi:
webaiprovider_browser_auth = { package = "webai-provider-browser-auth", path = "bindings/rust/browser-auth" }
```

```bash
cargo test
```

### Node.js (`webai-provider` ve `@webai-provider/browser-auth`)

3.2.0 sürümünde `cmake --install build/release --prefix "$PWD/target/local"` çekirdeğin başlıklarını ve kitaplıklarını yerel dizine kurar. `WP_CORE_LIB_DIR` için kurulan statik kitaplığın dizinini kullanın. Node eklentisi için Node ve libuv başlıkları gerekir. Derleme sonrasında `npm run test:offline` ile hesap kullanmadan SDK sözleşmelerini doğrulayın.

npm 12 ile çevrimdışı kurulum için derlemeden sonra depo kökünde `npm run pack:local` çalıştırın. `target/npm-local/` altında oluşan platforma özel paketi Linux x64 tüketici projesinde `npm install --offline /tam/yol/webai-provider-3.2.0-linux-x64.tgz` komutuyla kurun. Bu yerel paket derlenmiş eklentiyi içerir, aynı sistem kitaplıklarını gerektirir ve kurulum betiği çalıştırmaz. Normal kaynak paketi ve CI paketlerinin davranışı değişmez.

**Node.js 18+** ve `node-gyp` gerekir. Yerel eklentiler saf C99 Node-API (`wp_napi.c`) köprüsünü `libwebaiprovider` üzerine derler:

Önce yerel kütüphaneleri derleyin. Depoda çalışırken `npm install` mevcut CMake `release` derlemesini kullanır. npm üzerinden kurulumda önce `WP_CORE_LIB_DIR` değerini aynı sürüme ait statik kütüphanelerin bulunduğu dizinin tam yoluna ayarlayın. Bağlayıcıları yeniden derlemek için `npm run build` kullanın. Doğrudan `node-gyp rebuild` çalıştırmak CMake çıktılarıyla birlikte `build/` dizinini siler.

npm bağımlılıkların kurulum betiklerini engellerse `npm install-scripts ls` ile listeyi inceleyin. Uygulama projesinde yalnızca güvendiğiniz paketlere izin verin ve `npm ci` ile kurulumu tekrarlayın.

```bash
# Ana Node.js eklentisini derle ve test et
npm run build
npm test

# İsteğe bağlı @webai-provider/browser-auth eklentisi
npm --prefix bindings/nodejs/browser-auth run build
npm --prefix bindings/nodejs/browser-auth test
```

[Yukarı dön](#konu-dizini)

---

## Hızlı Başlangıç: 4 Dilde İlk İstem

Aşağıdaki örnekler eldeki oturum çerezleriyle istemci açıp ilk yanıtı akış üzerinden okur (tarayıcıdan otomatik çerez alma bir sonraki bölümdedir).

### 1. C (`C99 ABI`)

```c
#include <stdio.h>
#include "webaiprovider/webaiprovider.h"

static int on_stream_event(const wp_stream_event_t *ev, void *userdata) {
    (void)userdata;
    if (ev->kind == WP_EVENT_OUTPUT_DELTA && ev->text.data != NULL) {
        fwrite(ev->text.data, 1, ev->text.len, stdout);
        fflush(stdout);
    }
    return 0; /* 0 = devam et; sıfır dışı = akışı iptal et (WP_ERR_CANCELLED) */
}

int main(void) {
    wp_error_t err;
    wp_error_init(&err);

    wp_runtime_options_t rt_opts;
    wp_runtime_options_init(&rt_opts);
    wp_runtime_t *rt = NULL;
    if (wp_runtime_create(&rt_opts, &rt, &err) != WP_OK) goto fail;

    wp_kv_t cookies[] = {
        {WP_STR_LIT("__Secure-next-auth.session-token"), WP_STR_LIT("<tokeniniz>")},
    };
    wp_account_options_t acc_opts;
    wp_account_options_init(&acc_opts);
    acc_opts.provider = WP_PROVIDER_CHATGPT;
    acc_opts.id = WP_STR_LIT("kisisel");
    acc_opts.cookies = (wp_kv_list_t){cookies, 1};

    wp_account_t *account = NULL;
    if (wp_account_create(rt, &acc_opts, &account, &err) != WP_OK) goto fail;

    wp_client_options_t cli_opts;
    wp_client_options_init(&cli_opts);
    wp_client_t *client = NULL;
    if (wp_client_create(rt, account, &cli_opts, &client, &err) != WP_OK) goto fail;
    if (wp_client_open(client, &err) != WP_OK) goto fail;

    wp_chat_send_options_t send_opts;
    wp_chat_send_options_init(&send_opts);
    send_opts.prompt = WP_STR_LIT("Merhaba! Kendini iki cümleyle tanıt.");

    wp_timing_snapshot_t timing = {.struct_size = sizeof(timing)};
    if (wp_chats_send_stream(client, &send_opts, on_stream_event, NULL, &timing, &err) != WP_OK) {
        goto fail;
    }

    printf("\n%.1f ms içinde tamamlandı\n", timing.total_ms);
    wp_client_close(client, &err);
    wp_client_destroy(client);
    wp_account_destroy(account);
    wp_runtime_destroy(rt);
    wp_error_reset(&err);
    return 0;

fail:
    fprintf(stderr, "Hata [%s]: %.*s\n", err.code, (int)err.message_len, err.message ? err.message : "");
    wp_error_reset(&err);
    return 1;
}
```

> **C++20 RAII seçeneği:** `#include "webaiprovider/webaiprovider.hpp"` ile tüm tutamaçları (`wp::Runtime`, `wp::Account`, `wp::Client`, `wp::CancelToken`, `wp::SseDecoder`, `wp::JspbDecoder`) `wp::Result<T>` döndüren move-only C++ sınıfları olarak kullanabilirsin.

### 2. Python (`webai-provider`)

Asenkron (`AsyncChatGPTWebAIProvider`) ve senkron (`ChatGPTWebAIProvider`) sınıfların ikisi de `async with` / `with` ile oturumu güvenle kapatır:

```python
import asyncio
from webaiprovider import AsyncChatGPTWebAIProvider, WebAIAccount, WebAIProviderType


async def main() -> None:
    account = WebAIAccount.from_browser(WebAIProviderType.CHATGPT, browser="firefox")

    async with AsyncChatGPTWebAIProvider(account) as provider:
        response = await provider.ask("Merhaba! Kendini iki cümleyle tanıt.")
        print(response.text)


asyncio.run(main())
```

Senkron kullanımda her çağrı doğrudan çağıran thread üzerinde bloklayarak yürür:

```python
from webaiprovider import ChatGPTWebAIProvider, WebAIAccount, WebAIProviderType

account = WebAIAccount.from_cookies(
    WebAIProviderType.CHATGPT,
    {"__Secure-next-auth.session-token": "<tokeniniz>"},
)
with ChatGPTWebAIProvider(account) as provider:
    response = provider.ask("Merhaba! Kısaca kendini tanıt.")
    print(response.text)
```

### 3. Rust (`webai-provider`)

Bloklayan kullanım (`Client`):

```rust
use webaiprovider::{
    Account, ChatSendOptions, Client, ProviderType, Runtime, StreamEventKind,
};

fn main() -> webaiprovider::Result<()> {
    let rt = Runtime::new()?;
    let account = Account::from_cookies(
        &rt,
        ProviderType::ChatGPT,
        &[("__Secure-next-auth.session-token", "<tokeniniz>")],
    )?;

    let mut client = Client::create(&rt, &account)?;
    client.open()?;

    let opts = ChatSendOptions::default();
    let timing = client.chats().send_stream("Merhaba! Kendini iki cümleyle tanıt.", &opts, |ev| {
        if ev.kind == StreamEventKind::OutputDelta {
            print!("{}", ev.text);
        }
        true // true = akışa devam; false = erken iptal (ErrorKind::Cancelled)
    })?;

    println!("\n{:.1} ms içinde tamamlandı", timing.total_ms);
    client.close()?;
    Ok(())
}
```

Motordan bağımsız asenkron kullanım (`AsyncClient` — `tokio`, `smol`, `async-std`, `tauri` vb. tüm yürütücülerle harici crate bağımlılığı olmadan çalışır):

```rust
use webaiprovider::{
    Account, AsyncChatSendOptions, AsyncClient, ProviderType, Runtime, StreamEventKind,
};

async fn run() -> webaiprovider::Result<()> {
    let rt = Runtime::new()?;
    let account = Account::from_cookies(
        &rt,
        ProviderType::ChatGPT,
        &[("__Secure-next-auth.session-token", "<tokeniniz>")],
    )?;

    let client = AsyncClient::create(&rt, &account)?;
    client.open().await?;

    let mut stream = client
        .chats()
        .stream("Merhaba! Kendini iki cümleyle tanıt.", &AsyncChatSendOptions::default());
    while let Some(item) = stream.next().await {
        let ev = item?;
        if ev.kind == StreamEventKind::OutputDelta {
            print!("{}", ev.text);
        }
    }

    client.close().await?;
    Ok(())
}
```

### 4. Node.js (`webai-provider`)

```js
import { Account, Client, ProviderType, Runtime, StreamEventKind } from "webai-provider";

const runtime = new Runtime(0);
const account = new Account(
  runtime,
  ProviderType.ChatGPT,
  { "__Secure-next-auth.session-token": "<tokeniniz>" },
  { id: "kisisel" }
);

const client = new Client(runtime, account);
await client.open();
try {
  for await (const ev of client.chats.stream("Merhaba! Kendini iki cümleyle tanıt.")) {
    if (ev.kind === StreamEventKind.OutputDelta) {
      process.stdout.write(ev.text);
    }
  }
} finally {
  await client.close();
}
```

[Yukarı dön](#konu-dizini)

---

## Temel Yaşam Döngüsü Kavramları (`Runtime`, `Account`, `Client`)

1. **`Runtime` (`wp_runtime_t` / Python içinde gizli `_core.Runtime` tekili / Rust ve Node’da `Runtime`):** Paylaşılan `CURLSH*` bağlantı, DNS ve TLS oturum havuzu ile işçi havuzunu yönetir. Tek bir `Runtime` nesnesini uygulamada ortak kullan.
2. **`Account` (`wp_account_t` / `WebAIAccount` / `Account`):** Sağlayıcı türünü (`chatgpt`, `claude`, `gemini`, `grok`), çerezleri ve kimlik bilgilerini bağlar. `session_fingerprint()` yöntemi, gizli çerez değerlerini açığa çıkarmadan deterministik SHA-256 oturum parmak izi üretir. Python’da `WebAIAccount` nesnesi açılıştan sonraki 300 saniye boyunca doğrulanmış oturum ve model önbelleğini korur.
3. **`Client` / `Provider` (`wp_client_t` / `WebAIProvider` / `AsyncWebAIProvider` / `Client`):** Aktif ağ oturumudur (`CREATED` → `OPENING` → `OPEN` | `OPEN_FAILED` → `CLOSING` → `CLOSED` | `CLOSE_FAILED`). İş bitince mutlaka kapatılmalıdır (`with` / `async with`, C `wp_client_close` + `wp_client_destroy`, Rust `close()`, Node `finally { await client.close(); }`). Kapanmış (`CLOSED`) bir nesne tekrar `open()` edilemez; aynı `Account` ile yeni bir örnek oluşturulur.

[Yukarı dön](#konu-dizini)

---

## Tarayıcıdan Çerez Okuma (`browser-auth` Eklentileri)

Tarayıcı profil keşfi ve SQLite/anahtarlık tabanlı çerez şifre çözümü çekirdekten ayrılmış isteğe bağlı **browser-auth** eklentilerinde yaşar; böylece mobil veya sunucu derlemeleri (`WP_BUILD_ADDONS=OFF`) tarayıcı bağımlılığı taşımaz.

### Desteklenen Tarayıcılar ve İşletim Sistemi Notları

Desteklenen tarayıcı adları: `"chrome"`, `"chromium"`, `"brave"`, `"brave-origin"`, `"edge"` (`"msedge"`), `"vivaldi"`, `"firefox"`, `"zen"`, `"safari"` *(macOS)*. Tarayıcı belirtilmezse işletim sisteminin varsayılan tarayıcısı algılanır.

- **Linux:** GNOME Keyring veya KWallet kilidinin açık olması gerekir.
- **macOS:** İlk okumada Keychain izni istenebilir.
- **Windows / Chromium:** Güncel Chrome/Edge sürümleri `Cookies` veritabanını kilitleyebilir veya v20 App-Bound Encryption uygulayabilir. Sorun yaşarsan tarayıcıyı kapatıp tekrar dene, canlı **CDP okuması** (`cdp_extract_cookies`) kullan, Python’da `WebAIAccount.from_login()` ile geçici profilden giriş yap ya da çerezleri JSON olarak doğrudan ver.

### Profiller ve Çevrimdışı Çerez Okuma

#### 1. C (`include/webaiprovider/browser_auth.h`)

```c
#include <stdio.h>
#include "webaiprovider/browser_auth.h"

wp_error_t err;
wp_error_init(&err);

wp_browser_profile_list_t profiles = {0};
if (wp_browser_list_profiles(WP_STR_LIT("firefox"), &profiles, &err) == WP_OK) {
    for (size_t i = 0; i < profiles.count; ++i) {
        printf("Profil: %s -> %s\n", profiles.items[i].name.data, profiles.items[i].path.data);
    }
    wp_browser_profile_list_free(&profiles);
}

wp_browser_cookie_list_t cookies = {0};
if (wp_browser_extract_cookies(WP_PROVIDER_CHATGPT, WP_STR_LIT("firefox"), &cookies, &err) == WP_OK) {
    for (size_t i = 0; i < cookies.count; ++i) {
        printf("Çerez %.*s=%.*s\n",
               (int)cookies.items[i].name.len, cookies.items[i].name.data,
               (int)cookies.items[i].value.len, cookies.items[i].value.data);
    }
    wp_browser_cookie_list_free(&cookies);
}
wp_error_reset(&err);
```

Belirli bir profil dizinini hedeflemek için `wp_browser_extract_cookies_from_profile(provider, browser, profile_dir, &cookies, &err)` çağrılır.

#### 2. Python (`webai-provider` ve `webaiprovider-browser-auth`)

`WebAIAccount.from_browser()` doğrudan yerel `webaiprovider_browser_auth` C eklentisini kullanır, yalnızca hedef sağlayıcıya ait izinli çerezleri bellek içi `MemoryCredentialStore`’a aktarır ve diske kendiliğinden dosya yazmaz:

```python
from webaiprovider import WebAIAccount, WebAIProviderType
from webaiprovider.errors import (
    ProfileDatabaseError,
    ProfileKeyringError,
    ProfileSessionNotFoundError,
)
import webaiprovider_browser_auth as browser_auth  # isteğe bağlı eklentiye doğrudan erişim

profiller = browser_auth.list_profiles("firefox")

try:
    account = WebAIAccount.from_browser(
        WebAIProviderType.GEMINI,
        browser="chrome",
        profile=None,
        id="kisisel-gemini",
        name="Chrome Gemini",
    )
except ProfileSessionNotFoundError:
    print("Chrome içinde açık bir Gemini oturumu bulunamadı.")
except ProfileDatabaseError:
    print("Çerez veritabanı kilitli; tarayıcıyı kapatıp tekrar deneyin.")
except ProfileKeyringError:
    print("Sistem anahtarlığı kilitli.")
```

#### 3. Rust (`webai-provider-browser-auth`)

```rust
use webaiprovider::{Account, ProviderType};
use webaiprovider_browser_auth::prelude::*;

// Tek satırda Account / Client / AsyncClient (BrowserAuth trait'leri üzerinden):
let account = Account::from_browser(ProviderType::ChatGPT, Some("firefox"), None)?;
let client = Client::from_browser(ProviderType::ChatGPT, Some("firefox"), None)?;

// Asenkron (motordan bağımsız):
// let account = Account::from_browser_async(ProviderType::ChatGPT, Some("firefox"), None).await?;
// let async_client = AsyncClient::from_browser_async(ProviderType::ChatGPT, Some("firefox"), None).await?;
```

Ayrıca `extract_cookies_from_profile`, `default_browser`, `from_cdp`, `from_login` ile çekirdek içinde `Account::from_store` / `Client::from_store` / `AsyncClient::from_store` da sunulur.

#### 4. Node.js (`webai-provider` ve `@webai-provider/browser-auth`)

```js
import { Account, ProviderType, WebAIProvider } from "webai-provider";

// Tek satırda Account veya açık WebAIProvider (@webai-provider/browser-auth paketini dinamik yükler):
const account = await Account.fromBrowser(ProviderType.ChatGPT, { browser: "firefox" });
await using provider = await WebAIProvider.fromBrowser(ProviderType.ChatGPT, { browser: "firefox" });
```

Ayrıca `Account.fromCookies`, `Account.fromStore`, `Account.fromCdp`, `Account.fromLogin`, `Account.defaultBrowser` ve eşlenik `WebAIProvider.fromStore` / `fromCdp` / `fromLogin` metotları da dışa aktarılır.

### Canlı CDP Çerez Okuma ve Etkileşimli Giriş

Disk üzerindeki çerez şifresi çözülemediğinde (ör. Windows v20 App-Bound Encryption), Chromium’u `--remote-debugging-port=9222` ile başlatıp yalnızca loopback üzerindeki Chrome DevTools Protocol WebSocket’i (çekirdekteki `wp_ws_*` ile) üzerinden canlı çerez okuyabilir veya dört dilde de yerel etkileşimli tarayıcı girişini kullanabilirsin:

- **C (`browser_auth.h`):**
  ```c
  /* Çerezleri doğrudan hazır wp_account_t* nesnesine dönüştür: */
  wp_account_t *acc = NULL;
  wp_browser_account_from_cdp(rt, WP_PROVIDER_CHATGPT, WP_STR_LIT("http://127.0.0.1:9222"),
                              10000, cancel_tok, NULL, &acc, &err);
  wp_browser_account_from_login(rt, WP_PROVIDER_CHATGPT, WP_STR_LIT("chrome"), WP_STR_LIT(""),
                                120000, 0, cancel_tok, NULL, &acc, &err);
  ```
- **Python (`webai-provider` ve `webaiprovider-browser-auth`):**
  - `WebAIAccount.from_login(...)` etkileşimli giriş penceresi açıp doğrudan `WebAIAccount` döner.
  - `WebAIAccount.from_cdp(provider, "http://127.0.0.1:9222")` yerel CDP ucundan çerez alıp `WebAIAccount` oluşturur.
- **Rust (`webai-provider-browser-auth`):**
  `use webaiprovider_browser_auth::prelude::*;` ile `Account::from_cdp(...)`, `Client::from_login(...)` ve `AsyncClient::from_login_async(...).await`.
- **Node.js (`webai-provider` ve `@webai-provider/browser-auth`):**
  `await Account.fromCdp(...)` ve `await WebAIProvider.fromLogin(...)`.

[Yukarı dön](#konu-dizini)

---

## Doğrudan Çerezler, Politikalar ve Kimlik Depoları

### Çerez Doğrulama ve Gerekli Anahtarlar

Dört dilde de oturum açmadan önce çerez politikası doğrulanabilir:
- **C:** `wp_cookie_policy_get` / `wp_cookie_policy_validate`
- **Python:** `WebAIAccount.from_cookies(provider, cookies_or_path, ...)`
- **Rust:** `cookie_policy_info(provider)` / `cookie_policy_validate(provider, &pairs)`
- **Node.js:** `cookiePolicyInfo(provider)` / `cookiePolicyValidate(provider, record)`

| Sağlayıcı | Temel Oturum Çerezi |
| --- | --- |
| **ChatGPT** | `__Secure-next-auth.session-token` |
| **Claude** | `sessionKey` |
| **Gemini** | `__Secure-1PSID` |
| **Grok** | `sso` *(veya `sso-rw`)* |

- **ChatGPT:** Alternatif olarak `__Secure-authjs.session-token` da kabul edilir; yararlı ek çerezler `__Host-next-auth.csrf-token`, `oai-did`, `__cf_bm` ve `cf_clearance` içerir.
- **Claude:** Yararlı ek çerezler `lastActiveOrg`, `anthropic-device-id`, `__cf_bm` ve `cf_clearance` içerir.
- **Gemini:** Yararlı ek çerezler `OSID`, `__Secure-OSID`, `__Secure-1PSIDTS`, `__Secure-1PSIDCC`, `SID` ve `SIDCC` içerir.
- **Grok:** Yararlı ek çerezler `sso-rw`, `__cf_bm` ve `cf_clearance` içerir.

### Python `CredentialStore` (`FileCredentialStore` / `MemoryCredentialStore`)

Python’da `account.store()` arka plandaki depoyu verir. Oturum sırasında çerez yenilendiğinde (ör. Gemini `RotateCookies`) `FileCredentialStore` değişiklikleri `0o600` izinli geçici dosyaya `os.fsync` sonrasında atomik olarak yazar (maks. 1 MiB):

```python
from pathlib import Path
from webaiprovider import FileCredentialStore, WebAIAccount, WebAIProviderType

store = FileCredentialStore(Path.home() / ".config" / "myapp" / "gemini.json")
if not store.exists():
    browser_acc = WebAIAccount.from_browser(WebAIProviderType.GEMINI)
    store.save(browser_acc.store().load())

account = WebAIAccount.from_cookies(WebAIProviderType.GEMINI, store, id="gemini-local")
```

Özel veritabanı veya şifreli kasa için `CredentialStore` protokolünü (`load`, `save`, `exists`, `delete`) uygulayan kendi sınıfını `WebAIAccount(..., credentials=...)` parametresine verebilirsin.

[Yukarı dön](#konu-dizini)

---

## Oturum Durumu ve Doğrulama (`session_status`, `authenticate`, `forget_session`)

- **4 Dilde Ortak Denetim (`Client`):**
  - Yaşam döngüsü durumu: `wp_client_lifecycle_state(client)` *(C)*, `provider.lifecycle_state` *(Python)*, `client.lifecycle_state()` *(Rust)*, `client.lifecycleState()` *(Node.js)*.
  - Yetenek denetimi: `wp_client_has_capability` *(C)*, `provider.capabilities` *(Python)*, `client.has_capability` *(Rust)*, `client.hasCapability` *(Node.js)*.
- **Python Yüksek Seviye Oturum İşlemleri:**
  - `session_status() -> SessionStatus`: Yerel bilinen oturum durumunu verir (`UNKNOWN`, oturumun geçersiz olduğunu kanıtlamaz).
  - `authenticate() -> SessionStatus`: Uzak sunucuda oturumu doğrular ve model/oturum önbelleklerini sıfırlar.
  - `forget_session() -> SessionStatus`: Kayıtlı çerezleri (`store().delete()`) ve bellek içi önbellekleri temizler.

[Yukarı dön](#konu-dizini)

---

[← Belge Haritası](README.md) · **Sonraki:** [02 · Sohbetler, Yanıtlar ve Akış →](chats-and-streaming.md)
