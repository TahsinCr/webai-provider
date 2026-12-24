[![CI][ci-shield]][ci-url]
[![Native C99 / C++20][native-shield]][arch-docs]
[![Rust 2021][rust-shield]][rust-url]
[![Python 3.10+][python-shield]][python-url]
[![Node.js 18+][node-shield]][node-url]
[![Cargo][cargo-shield]][cargo-url]
[![PyPI][pypi-shield]][pypi-url]
[![npm][npm-shield]][npm-url]
[![TypeScript Types][ts-shield]][npm-url]
[![GPL-3.0-only][license-shield]][license]
[![Sponsor][sponsor-shield]][sponsor-url]

[English][readme-en] | **Türkçe** | [Русский][readme-ru]

# WebAI Provider

[Depo][repository] · [Değişiklik Günlüğü][changelog] · [Son Sürüm][releases] · [Belgeler][docs] · [Mimari][arch-docs] · [GPL-3.0 Lisansı][license]

**ChatGPT, Claude, Gemini ve Grok web oturumları için C/C++20, Python, Rust ve Node.js genelinde ortak tek bir yerel çekirdek (`libwebaiprovider`).**

Her dilde kırılgan web protokollerini baştan yazmayın. WebAI Provider; yüksek performanslı **C++20 / C99 ABI yerel motorunu** **C/C++20**, **Python** (asenkron ve bloklayan), **Rust** (senkron ve çalışma zamanından bağımsız asenkron) ve **Node.js** (N-API v8 + TypeScript) için tutarlı SDK'larla birleştirir; yerel çerez ve CDP okuma için de isteğe bağlı masaüstü **`browser-auth`** eklentilerini sunar.

> **Kapsam notu:** WebAI Provider, web AI sohbet oturumları için bağımsız bir istemci kütüphanesidir. Kullanılabilen modeller, özellikler ve kullanım sınırları web AI aboneliğinize ve hesap düzeyinize bağlıdır. ChatGPT ve Claude istekleri birleşik hesap kullanım kotalarından düşer; Gemini'nin ise ayrı bir web kotası vardır. Sağlayıcı web siteleri ve özel web protokolleri önceden haber verilmeksizin değişebilir. Bu projenin OpenAI, Anthropic, Google veya xAI ile resmi bir bağlantısı yoktur.

[Paketler ve SDK'lar][packages] · [Kurulum ve Derleme][install] · [Hızlı Başlangıç][quick-start] · [Mimari][architecture] · [Güvenlik][security] · [Geliştirme][development] · [Bağımlılıklar][dependencies]

---

## Paketler ve SDK'lar

Dört dil hedefi de aynı `libwebaiprovider` C99 ABI ve C++20 çekirdeğini paylaşır. Masaüstü **browser-auth** eklentileri ayrı paketlenir; mobil ve sunucu derlemelerinde (`WP_BUILD_ADDONS=OFF`) hiçbir yerel tarayıcı veya çerez veritabanı bağımlılığı bulunmaz.

| Dil | Çekirdek Paket | Masaüstü `browser-auth` Eklentisi | Çalışma Zamanı / Standart |
| --- | --- | --- | --- |
| **C / C++20** | `libwebaiprovider` *(CMake statik/paylaşımlı)* | `libwebaiprovider_browser_auth` | C99 ABI / C++20 |
| **Python** | [`webai-provider`][pypi-url] *(PyPI)* | [`webaiprovider-browser-auth`][pypi-auth-url] *(PyPI)* | Python 3.10+ (senkron ve `asyncio`) |
| **Rust** | [`webai-provider`][cargo-url] *(crates.io)* | [`webai-provider-browser-auth`][cargo-auth-url] | Rust 2021 (senkron ve runtime-bağımsız async) |
| **Node.js** | [`webai-provider`][npm-url] *(npm)* | [`@webai-provider/browser-auth`][npm-auth-url] | Node.js 18+ (N-API v8 + TypeScript) |

> **[Türkçe belgeler][docs]** · **[English docs][docs-en]** — kurulum rehberleri, canlı akış, modeller, projeler, [araçlar ve derin araştırma][tools-docs], [ses ve konuşmayı metne çevirme][audio-docs] ile **C, Python, Rust ve Node.js** için çok dilli API başvurusu.

---

> **Gözlemlenen ChatGPT canlı ses sınırları (2026-12-22, 16 kHz mono PCM16 gerçek konuşma):** `4.50 MiB` toplu akış (`147.46 sn`) `push` sırasında kabul edildi (`230` partial) ancak `finish` `29.18 sn`'de `WP_ERR_TRANSCRIPTION` (`302`) döndürdü; `35.00 sn` gerçek zamanlı konuşma final metinle başarıyla tamamlandı (`30 sn` kesin sunucu kesmesi değil, istemci yapılandırma değeridir); oturum TTL'i sunucu tarafında `~300 sn`'dir (`session.expires_at_ms` `+299.85 sn`) ve boşta proaktif süre dolma olayı gelmez — süre dolduktan sonra `finish` çağrısı `WP_ERR_TRANSCRIPTION` (`"Dictation session ... was not found."`) döndürür.

## Kurulum ve Derleme

### 1. C / C++20 (CMake)

```bash
cmake --preset release
cmake --build --preset release

# Android/iOS veya sunucu derlemelerinde isteğe bağlı masaüstü browser-auth eklentilerini dışarıda bırakın:
cmake -B build/mobile -DWP_BUILD_ADDONS=OFF -DWP_BUILD_BENCHMARKS=OFF -DWP_BUILD_TESTS=OFF
```

### 2. Python

```bash
pip install webai-provider
# İsteğe bağlı yerel masaüstü tarayıcı profili ve çerez okuma eklentisi:
pip install "webai-provider[browser-auth]"
```

### 3. Rust

```bash
cargo add webai-provider
# İsteğe bağlı masaüstü tarayıcı çerez ve CDP okuma crate'i:
cargo add webai-provider-browser-auth
```

### 4. Node.js

`linux-x64`, `linux-arm64`, `darwin-arm64`, `darwin-x64` ve `win32-x64` için hazır N-API ikili dosyalarıyla gelir (gerekirse CMake kaynak derlemesine otomatik düşer):

```bash
npm install webai-provider
# İsteğe bağlı masaüstü tarayıcı çerez ve CDP okuma eklentisi:
npm install @webai-provider/browser-auth
```

---

## Hızlı Başlangıç

> Aşağıdaki tüm **browser-auth** örnekleri tarayıcı/profil argümanları boş bırakıldığında otomatik olarak **işletim sisteminizin varsayılan tarayıcısı ve varsayılan profilinden** çerez çeker. Algılanan profilleri listelemek için `list_profiles` / `Account.listProfiles` çağırabilir ve başka bir tarayıcı/profil hedeflemek için `browser` (ör. `"chrome"`, `"firefox"`, `"edge"`, `"brave"`) ile `profile` kimliğini verebilirsiniz. Başsız sunucularda, mobilde (`WP_BUILD_ADDONS=OFF`) veya diskten çerez çözme engellendiğinde (ör. Windows `v20` App-Bound Encryption) `from_login`, `from_cdp`, `from_store` ya da doğrudan `from_cookies` kullanın.

### C (`C99 ABI`)

```c
#include <stdio.h>
#include "webaiprovider/webaiprovider.h"
#include "webaiprovider/browser_auth.h"

static int on_event(const wp_stream_event_t *ev, void *userdata) {
    (void)userdata;
    if (ev->kind == WP_EVENT_OUTPUT_DELTA && ev->text.data != NULL) {
        fwrite(ev->text.data, 1, ev->text.len, stdout);
        fflush(stdout);
    }
    return 0; /* 0 = devam; sıfır dışı = iptal (WP_ERR_CANCELLED) */
}

int main(void) {
    wp_error_t err;
    wp_error_init(&err);

    wp_runtime_options_t rt_opts;
    wp_runtime_options_init(&rt_opts);
    wp_runtime_t *rt = NULL;
    wp_runtime_create(&rt_opts, &rt, &err);

    /* İsteğe bağlı: algılanan profilleri listeleyin (items[i].browser, items[i].id, items[i].name) */
    wp_browser_profile_list_t profiles = {0};
    wp_browser_list_profiles(WP_STR_LIT(""), NULL, &profiles, &err);
    wp_browser_profile_list_free(&profiles);

    /* Boş değerler OS varsayılan tarayıcı & profilini seçer; belirli bir profil için ör.
       WP_STR_LIT("firefox"), WP_STR_LIT("default-release") verebilirsiniz. */
    wp_account_t *acc = NULL;
    wp_browser_account_from_browser(
        rt, WP_PROVIDER_CHATGPT, WP_STR_LIT(""), WP_STR_LIT(""), NULL, &acc, &err);

    wp_client_options_t cli_opts;
    wp_client_options_init(&cli_opts);
    wp_client_t *client = NULL;
    wp_client_create(rt, acc, &cli_opts, &client, &err);
    wp_client_open(client, &err);

    wp_chat_send_options_t send_opts;
    wp_chat_send_options_init(&send_opts);
    send_opts.prompt = WP_STR_LIT("Merhaba!");
    wp_timing_snapshot_t timing = {.struct_size = sizeof(timing)};
    wp_chats_send_stream(client, &send_opts, on_event, NULL, &timing, &err);

    wp_client_close(client, &err);
    wp_client_destroy(client);
    wp_account_destroy(acc);
    wp_runtime_destroy(rt);
    wp_error_reset(&err);
    return 0;
}
```

### Python (`AsyncWebAIProvider` & `WebAIProvider`)

```python
import asyncio
from webaiprovider import AsyncChatGPTWebAIProvider, OutputDelta, WebAIAccount, WebAIProviderType


async def main() -> None:
    # İsteğe bağlı: profilleri listeleyin; argümansız çağrıda varsayılan tarayıcı & profil seçilir
    _profiles = WebAIAccount.list_profiles()
    account = WebAIAccount.from_browser(WebAIProviderType.CHATGPT)
    # Belirli bir tarayıcı/profil seçmek için:
    # account = WebAIAccount.from_browser(WebAIProviderType.CHATGPT, browser="firefox", profile="default-release")

    async with AsyncChatGPTWebAIProvider(account) as provider:
        models = await provider.models.list()
        chat = await provider.chats.create("Hızlı başlangıç")
        operation = chat.responses.create("Merhaba!", model=models[0])

        async for event in operation.stream():
            if isinstance(event, OutputDelta):
                print(event.delta, end="", flush=True)


asyncio.run(main())
```

Bloklayan kodda `ChatGPTWebAIProvider(account)` arka planda ayrı bir olay döngüsü başlatmadan doğrudan çağıran iş parçacığında çalışır.

### Rust (`webai-provider` + `webai-provider-browser-auth`)

```rust
use webaiprovider::{
    Account, AsyncChatGPTWebAIProvider, ChatGPTModels, ChatGPTWebAIProvider,
    StreamEventKind, ToolKind,
};
use webaiprovider_browser_auth::prelude::*;

// İsteğe bağlı: profilleri listeleyin (`Account::list_profiles(Some("firefox"))`)
let _profiles = Account::list_profiles(None)?;

// Bloklayan (çağıran iş parçacığı; None/None varsayılan tarayıcı & profili kullanır):
let provider = ChatGPTWebAIProvider::from_browser(None, None)?;
// Belirli bir tarayıcı/profil seçmek için:
// let provider = ChatGPTWebAIProvider::from_browser(Some("firefox"), Some("default-release"))?;
provider.open()?;
let reply = provider
    .chats()
    .send("Merhaba!")
    .model(ChatGPTModels::GPT_6_2_AUTO)
    .tool(ToolKind::WebSearch)
    .collect()?;
println!("{}", reply.text);
provider.close()?;

// Asenkron (çalışma zamanından bağımsız A2 reaktörü: tokio, smol, async-std, tauri vb.):
let async_provider = AsyncChatGPTWebAIProvider::from_browser_async(None, None).await?;
async_provider.open().await?;
let mut stream = async_provider.chats().send("Merhaba!").stream();
while let Some(item) = stream.next().await {
    let ev = item?;
    if ev.kind == StreamEventKind::OutputDelta { print!("{}", ev.text); }
}
async_provider.close().await?;
```

### Node.js (`webai-provider` + `@webai-provider/browser-auth`)

```ts
import {
  Account,
  ChatGPTModels,
  ChatGPTWebAIProvider,
  StreamEventKind,
} from "webai-provider";

// İsteğe bağlı: profilleri listeleyin (`await Account.listProfiles("firefox")`)
const _profiles = await Account.listProfiles();

// Varsayılan olarak OS varsayılan tarayıcı & profilini kullanır; seçmek için `{ browser, profile }` verin:
await using provider = await ChatGPTWebAIProvider.fromBrowser();
// await using provider = await ChatGPTWebAIProvider.fromBrowser({
//   browser: "firefox",
//   profile: "default-release",
// });

for await (const ev of provider.chats.stream("Merhaba!", { model: ChatGPTModels.GPT_6_2_AUTO })) {
  if (ev.kind === StreamEventKind.OutputDelta) process.stdout.write(ev.text);
}
```

---

## Mimari

- **Ortak C99 / C++20 Çekirdeği (`libwebaiprovider`):**
  - Bloklamayan yerel **A2 reaktörü** (`wp_reactor_*`, `libcurl` multi socket/timer geri çağrıları), birleşik akış motoru (`wp_operation_*`, gözlemci tekrarı ve `CURLPAUSE_RECV` geri basınç), atomik C99 kimlik bilgisi deposu (`wp_store_*`, `0o600` + `O_NOFOLLOW`), hiyerarşik `CancelToken`, `Account` + `CookiePolicy` + SHA-256 `session_fingerprint` ve kökene bağlı istemci yaşam döngüsü (`Created` → `Opening` → `Open` → `Closing` → `Closed`).
  - **ChatGPT** (SSE + C++ Sentinel VM + PoW/FNV-1a/XOR), **Claude** (SSE + organizasyon keşfi), **Gemini** (UTF-16 JSPB + anti-XSSI öneki) ve **Grok** (NDJSON) için ortak `BoundedCache` + `SingleFlight` model kataloğu, `verify_account`, `chats` CRUD (`prepare`, `edit`, `retry`, `branch`, `move_to_project`, `download_resource`), ek dosyalar (`attachments`), tam `projects` CRUD (`list_chats`, `options`, `memory_share`, `attachments`), Derin Araştırma (`start`, `approve`, `poll`, `cancel`) ve birleşik konuşmadan metne ses motorları (`audio_open_stream`, `transcribe`, `transcribe_stream`, `inspect`, `limits`).
  - Bağımsız artımlı `SseDecoder` ve `JspbDecoder`, sınırlı `lz4_compress` / `lz4_decompress`, HTTP `parse_retry_after_ms`, Markdown/kaynak/artifakt/dosya çıkarıcıları (`details.h`), kökene sabitlenmiş HTTP ve WebSocket taşıma katmanı (`wp_transport_*`, RFC 6455 ham yedekli `wp_ws_*`), `SentinelRuntime` ile takılabilir `wp_allocator_t` / `wp_transport_vtable_t`.
- **İsteğe Bağlı `browser-auth` Masaüstü Eklentileri:**
  - C, Python, Rust ve Node.js'te profil keşfi (`list_profiles`), Chromium `Local State` ve Firefox SQLite anlık görüntü çerez çıkarma (`extract_cookies`, `extract_cookies_from_profile`), canlı loopback CDP çerez yakalama (`cdp_extract_cookies`) ve etkileşimli tarayıcı girişi (`login_interactive`).
- **İdiyomatik Dil SDK'ları (`C++20`, `Python`, `Rust`, `Node.js`):**
  - İnce ve sıkı tipli `WebAIProvider` / `AsyncWebAIProvider` cepheleri, somut sağlayıcı alt sınıfları (`ChatGPTWebAIProvider`, `ClaudeWebAIProvider`, `GeminiWebAIProvider`, `GrokWebAIProvider`), elle yazılmış statik model/effort katalogları (`ChatGPTModels`, `ClaudeModels`, `GeminiModels`, `GrokModels`, `Models`), birleşik `Audio` / `AsyncAudio` ve `EventBus` (Python'da `flowevent`; C++20, Rust ve Node.js'te sıfır bağımlılıklı `flowevent` uyumlu `EventBus`). Asenkron I/O her dilin kendi reaktöründe (Python `asyncio`, Node.js `libuv`, Rust paylaşımlı C reaktörü) istek başına thread açmadan çalışır.

Ayrıntılar için [Yerel Çekirdek Mimarisi][arch-docs] ile [Olaylar, Taşıma Katmanı ve Hatalar][events-docs] belgelerine bakın.

---

## Güvenlik ve Davranış

- Tarayıcı kimlik bilgileri yalnızca yerel makinede okunur; hiçbir üçüncü parti sunucuya kimlik bilgisi veya mesaj gönderilmez.
- Çerez dosyalarını (`FileCredentialStore` dosyaları atomik olarak `0o600` ile yazar) ve belirteçleri günlüklerden ve kaynak kod deposundan uzak tutun.
- İndirme ve taşıma katmanı genel hedefleri doğrular, çözümlenen DNS adresini sabitler ve yönlendirmeleri (`3xx`) reddeder.
- `libwebaiprovider` ve `webai-provider`, `HTTP 429` (`RateLimited`) veya `POST` isteklerini körü körüne yeniden denemez; yeniden denemeden önce `message_submitted == false` / `RequestNotSentError` bilgisini kontrol edin.

### Gemini Aktarım Yöntemi ve Bot Koruması Notu

- **Kullanıcı için özet:** Google, Gemini'nin yeni web akışında bot koruması kontrollerini sıkılaştırdı. WebAI Provider hafif kalmak için arka planda gizli bir tarayıcı çalıştırmadığı ve bot doğrulamalarını aşmaya çalışmadığı için bilinçli olarak oturmuş eski doğrudan web aktarım yöntemini kullanmaya devam ediyor. Bu yüzden geçici/yeni sohbetler genelde hızlı akarken; kayıtlı (kalıcı) sohbetler, devam mesajları, tekrar denemeler ve Derin Araştırma tarayıcıya kıyasla daha yavaş dönebilir. Google çerezleri yenilediğinde nadiren hata (ör. `code=1097`) görülebilir; çerezleri tazelemek veya yeniden giriş yapmak sorunu çözer.
- **Teknik ayrıntılar:**
  - Motor, tarayıcısız `StreamGenerate` / `batchexecute` protokolünü `SNlM0e` / `f.sid` oturum belirteçleri, tamamlanmış `r_...` / `rc_...` devam üst verileri (`get_chat_async()` ve `send_stream_async()` içinde soğuk önbellek tamamlaması), yeni kalıcı/Derin Araştırma turları için `b[96] = 1`, not defteri sohbetleri için `MaZiqc` (`/notebooks/view`) ve ses transkripsiyonu için WebChannel v8 S3 batching (`256 KiB` / `16` frame üst sınırı) ile kullanır.
  - Yalnızca tarayıcıya özel yeni doğrulama katmanı (`BotGuard`/`WAA`) **bilinçli olarak taklit edilmez veya aşılmaz**; ayrıca headless tarayıcı köprüsü gömülmez. Böylece düşük CPU/bellek tüketimi korunur.
  - Akışlı HTTP aktarımlarında yavaş kalıcı Gemini yanıtlarının 60 sn'de erken kesilmemesi için düşük hız zaman aşımı (`CURLOPT_LOW_SPEED_LIMIT=1` + `CURLOPT_LOW_SPEED_TIME`), `max(base_timeout * 3, 180s)` üst sınırı ve Derin Araştırma için `120s` araç zaman aşımı kullanılır.

---

## Geliştirme ve Doğrulama

```bash
# Tüm dil test paketlerini çalıştırın (C/C++, Python, Rust, Node.js)
./run_tests.sh

# Tekil dil paketleri, ASan veya canlı sağlayıcı API matrisi
./tests/run_tests_c.sh
python bindings/python/tests/run_tests.py
./bindings/rust/tests/run_tests_rust.sh
./bindings/nodejs/tests/run_tests_node.sh
./run_live_tests.sh

# Lint, biçimlendirme, C99 benchmark'lar ve paketleme kontrolleri
ruff check . && ruff format --check .
./build/release/wp_benchmarks --quick
python -m build --sdist --wheel && twine check dist/*
```

Çevrimdışı saf C99 performans ve doğruluk paketi için [benchmarks/README.md][benchmarks-guide] kılavuzuna bakın.

---

## Bağımlılıklar ve Lisans

- **Yerel Çekirdek (`libwebaiprovider`):** C99/C++20, `libcurl` (veya `curl-impersonate`), OpenSSL/BoringSSL, `liblz4`, `yyjson` *(SQLite bağımlılığı yoktur)*.
- **Masaüstü `browser-auth` Eklentileri (`webaiprovider_browser_auth`):** `sqlite3` — **yalnızca** isteğe bağlı masaüstü eklentisinde yerel Chromium/Firefox tarayıcı çerez veritabanlarını okumak için kullanılır *(mobil/sunucu derlemelerinde `WP_BUILD_ADDONS=OFF` ile tamamen dışarıda bırakılır)*.
- **Python (`webai-provider`):** `webaiprovider._core` C eklentisi (`libwebaiprovider`), [flowevent][flowevent-repo] *(yerel çerez/CDP/etkileşimli tarayıcı girişi için isteğe bağlı `webai-provider[browser-auth]`)*.

**GPL-3.0-only** ile lisanslanmıştır. Ayrıntılar için [LICENSE][license] ve [COPYRIGHT][copyright] dosyalarına bakın.

[ci-shield]: https://img.shields.io/github/actions/workflow/status/TahsinCr/webai-provider/ci.yml?branch=main&event=push&label=CI&style=for-the-badge&logo=github&logoColor=white
[native-shield]: https://img.shields.io/badge/Native-C99%20%2F%20C%2B%2B20-00599C?style=for-the-badge&logo=c&logoColor=white
[rust-shield]: https://img.shields.io/badge/Rust-2021-CE422B?style=for-the-badge&logo=rust&logoColor=white
[python-shield]: https://img.shields.io/badge/Python-3.10%2B-3776AB?style=for-the-badge&logo=python&logoColor=white
[node-shield]: https://img.shields.io/badge/Node.js-18%2B-339933?style=for-the-badge&logo=nodedotjs&logoColor=white
[cargo-shield]: https://img.shields.io/crates/v/webai-provider?label=Cargo&style=for-the-badge&logo=rust&logoColor=white&color=CE422B
[pypi-shield]: https://img.shields.io/pypi/v/webai-provider?label=PyPI&style=for-the-badge&logo=pypi&logoColor=white&color=3776AB
[npm-shield]: https://img.shields.io/npm/v/webai-provider?label=npm&style=for-the-badge&logo=npm&logoColor=white&color=CB3837
[ts-shield]: https://img.shields.io/badge/Types-TypeScript-3178C6?style=for-the-badge&logo=typescript&logoColor=white
[license-shield]: https://img.shields.io/badge/License-GPL--3.0--only-007EC6?style=for-the-badge
[sponsor-shield]: https://img.shields.io/badge/Sponsor-EA4AAA?style=for-the-badge&logo=githubsponsors&logoColor=white

[ci-url]: https://github.com/TahsinCr/webai-provider/actions/workflows/ci.yml
[rust-url]: https://www.rust-lang.org/
[python-url]: https://www.python.org/downloads/
[node-url]: https://nodejs.org/
[cargo-url]: https://crates.io/crates/webai-provider
[cargo-auth-url]: https://crates.io/crates/webai-provider-browser-auth
[pypi-url]: https://pypi.org/project/webai-provider/
[pypi-auth-url]: https://pypi.org/project/webaiprovider-browser-auth/
[npm-url]: https://www.npmjs.com/package/webai-provider
[npm-auth-url]: https://www.npmjs.com/package/@webai-provider/browser-auth
[sponsor-url]: https://github.com/sponsors/TahsinCr

[readme-en]: README.md
[readme-ru]: README-RU.md
[packages]: #paketler-ve-sdklar
[install]: #kurulum-ve-derleme
[quick-start]: #hızlı-başlangıç
[architecture]: #mimari
[security]: #güvenlik-ve-davranış
[development]: #geliştirme-ve-doğrulama
[dependencies]: #bağımlılıklar-ve-lisans
[docs]: docs/tr/README.md
[docs-en]: docs/en/README.md
[arch-docs]: docs/tr/native-core.md
[events-docs]: docs/tr/events-transport-and-errors.md
[tools-docs]: docs/tr/tools-and-deep-research.md
[audio-docs]: docs/tr/audio-and-transcription.md
[benchmarks-guide]: benchmarks/README.md
[repository]: https://github.com/TahsinCr/webai-provider
[changelog]: CHANGELOG.md
[releases]: https://github.com/TahsinCr/webai-provider/releases/latest
[license]: LICENSE
[copyright]: COPYRIGHT
[flowevent-repo]: https://github.com/TahsinCr/python-flowevent
