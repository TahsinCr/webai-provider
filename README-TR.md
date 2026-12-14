[![CI][ci-shield]][ci-url]
[![PyPI][pypi-shield]][pypi-url]
[![C99 ABI / C++20][native-shield]][arch-docs]
[![Python 3.10+][python-shield]][python-url]
[![GPL-3.0-only][license-shield]][license]
[![Sponsor][sponsor-shield]][sponsor-url]

[English][readme-en] | **Türkçe** | [Русский][readme-ru]

# WebAI Provider (`v3.0.0`)

[Depo][repository] · [Değişiklik Günlüğü][changelog] · [Son Sürüm][releases] · [Yerel Çekirdek Mimarisi][arch-docs] · [GPL-3.0 Lisansı][license]

**ChatGPT**, **Claude**, **Gemini** ve **Grok** web oturumları için ortak **C++20 / C99 ABI yerel çekirdek (`libwebaiprovider`)** üzerinde çalışan çok dilli istemciler: **C/C++20**, **Python** (`webai-provider`, asenkron & bloklayan), **Rust** (`webaiprovider`) ve **Node.js** (`webaiprovider`, N-API v8 + TypeScript), ayrıca tarayıcı profil keşfi ve çerez/CDP okuma için isteğe bağlı masaüstü **`browser-auth`** eklentileri.

> **[Türkçe belgeler][docs]** · **[English docs][docs-en]** — kurulum/derleme rehberleri, canlı sohbet akışı, model/proje yönetimi, [araçlar ve derin araştırma][tools-docs], [ses ve konuşmayı metne çevirme][audio-docs] ile çok dilli API başvurusu tüm bölümlerde **C → Python → Rust → Node.js** sırasıyla anlatılır.

> **Not:** Kullanılabilen modeller, özellikler ve kullanım sınırları web AI aboneliğinize ve hesap düzeyinize göre değişiklik gösterir. Sağlayıcıların web siteleri ve özel protokolleri önceden haber verilmeksizin değişebilir. Bu proje bağımsızdır ve OpenAI, Anthropic, Google veya xAI ile resmi bir bağlantısı yoktur.

---

## Kurulum ve Derleme

Dört dil hedefi de ortak `libwebaiprovider` (`v3.0.0`) tabanını kullanır. Masaüstü **browser-auth** eklentileri ayrı tutulur; mobil/sunucu derlemelerinde (`WP_BUILD_ADDONS=OFF`) SQLite veya tarayıcı bağımlılığı gerekmez.

### 1. C (`C99 ABI` / `C++20` — CMake)

```bash
cmake --preset release
cmake --build --preset release
# Android/iOS veya sunucu için masaüstü eklentileri olmadan:
cmake -B build/mobile -DWP_BUILD_ADDONS=OFF -DWP_BUILD_BENCHMARKS=OFF -DWP_BUILD_TESTS=OFF
```

### 2. Python (`webai-provider` — Python 3.10+)

```bash
pip install webai-provider
# İsteğe bağlı yerel masaüstü tarayıcı profil ve çerez okuma eklentisi:
pip install -e ./bindings/python/browser-auth
```

### 3. Rust (`webaiprovider`)

Güvenli üst seviye görünümleri ve ham `webaiprovider::sys` FFI arayüzünü tek crate içinde birleştirir; isteğe bağlı `webaiprovider-browser-auth` eklentisiyle birlikte gelir:

```toml
[dependencies]
webaiprovider = { path = "bindings/rust/webaiprovider" }
webaiprovider-browser-auth = { path = "bindings/rust/browser-auth" }
```

### 4. Node.js (`webaiprovider` — Node 18+)

Saf C99 Node-API (`napi_async_work` + `napi_threadsafe_function`) köprüsü, TypeScript bildirimleri ve isteğe bağlı `@webaiprovider/browser-auth` eklentisi:

```bash
npm run build
npm --prefix bindings/nodejs/browser-auth run build
```

---

## Hızlı Başlangıç (`C` → `Python` → `Rust` → `Node.js`)

### 1. C (`C99 ABI`)

```c
#include <stdio.h>
#include "webaiprovider/webaiprovider.h"

static int on_event(const wp_stream_event_t *ev, void *userdata) {
    (void)userdata;
    if (ev->kind == WP_EVENT_OUTPUT_DELTA && ev->text.data != NULL) {
        fwrite(ev->text.data, 1, ev->text.len, stdout);
        fflush(stdout);
    }
    return 0; /* 0 = devam; sıfır dışı = akışı iptal et (WP_ERR_CANCELLED) */
}

int main(void) {
    wp_error_t err;
    wp_error_init(&err);

    wp_runtime_options_t rt_opts;
    wp_runtime_options_init(&rt_opts);
    wp_runtime_t *rt = NULL;
    wp_runtime_create(&rt_opts, &rt, &err);

    wp_kv_t cookies[] = {{WP_STR_LIT("__Secure-next-auth.session-token"), WP_STR_LIT("<token>")}};
    wp_account_options_t acc_opts;
    wp_account_options_init(&acc_opts);
    acc_opts.provider = WP_PROVIDER_CHATGPT;
    acc_opts.cookies = (wp_kv_list_t){cookies, 1};

    wp_account_t *acc = NULL;
    wp_account_create(rt, &acc_opts, &acc, &err);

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

### 2. Python (`AsyncWebAIProvider` ve `WebAIProvider`)

```python
import asyncio
from webaiprovider import AsyncChatGPTWebAIProvider, OutputDelta, WebAIAccount, WebAIProviderType


async def main() -> None:
    account = WebAIAccount.from_browser(WebAIProviderType.CHATGPT, browser="firefox")

    async with AsyncChatGPTWebAIProvider(account) as provider:
        models = await provider.models.list()
        chat = await provider.chats.create("Hızlı başlangıç")
        operation = chat.responses.create("Merhaba!", model=models[0])

        async for event in operation.stream():
            if isinstance(event, OutputDelta):
                print(event.delta, end="", flush=True)


asyncio.run(main())
```

Bloklayan kodlarda `ChatGPTWebAIProvider(account)` arka plan olay döngüsü açmadan doğrudan çağıran thread üzerinde çalışır. Çerez şifre çözmesi engellendiğinde (ör. Windows v20 App-Bound Encryption) `WebAIAccount.from_login(provider)` veya `browser-auth` CDP okuma yolunu kullanın.

### 3. Rust (`webaiprovider`)

```rust
use webaiprovider::{
    Account, AsyncChatSendOptions, AsyncClient, ChatSendOptions, Client, ProviderType, Runtime,
    StreamEventKind,
};

// Bloklayan kullanım (sıfır bağımlılık, çağıran thread):
let rt = Runtime::new()?;
let account = Account::from_cookies(&rt, ProviderType::ChatGPT, &[("__Secure-next-auth.session-token", "<token>")])?;
let mut client = Client::create(&rt, &account)?;
client.open()?;

client.chats().send_stream("Merhaba!", &ChatSendOptions::default(), |ev| {
    if ev.kind == StreamEventKind::OutputDelta { print!("{}", ev.text); }
    true
})?;
client.close()?;

// Asenkron kullanım (motordan bağımsız: tokio, smol, async-std, tauri vb. hepsinde çalışır):
let async_client = AsyncClient::create(&rt, &account)?;
async_client.open().await?;
let mut stream = async_client.chats().stream("Merhaba!", &AsyncChatSendOptions::default());
while let Some(item) = stream.next().await {
    let ev = item?;
    if ev.kind == StreamEventKind::OutputDelta { print!("{}", ev.text); }
}
async_client.close().await?;
```

### 4. Node.js (`webaiprovider`)

```js
import { Account, Client, ProviderType, Runtime, StreamEventKind } from "webaiprovider";

const runtime = new Runtime(0);
const account = new Account(runtime, ProviderType.ChatGPT, { "__Secure-next-auth.session-token": "<token>" });
const client = new Client(runtime, account);

await client.open();
for await (const ev of client.chats.stream("Merhaba!")) {
  if (ev.kind === StreamEventKind.OutputDelta) process.stdout.write(ev.text);
}
await client.close();
```

---

## Temel Mimari ve Özellikler

- **Ortak C99 / C++20 Tabanı (`libwebaiprovider`):**
  - Yerel `Runtime` (`CURLSH*` paylaşılan bağlantı/DNS/çerez havuzu), hiyerarşik `CancelToken` (`curl_multi_wakeup()` anlık kesme), `Account` + `CookiePolicy` + SHA-256 `session_fingerprint` ve origin-sınırlı `Client` yaşam döngüsü.
  - **ChatGPT** (SSE + C99 Sentinel PoW/FNV-1a/XOR), **Claude** (SSE + org keşfi), **Gemini** (UTF-16 JSPB + anti-XSSI öneki) ve **Grok** (NDJSON) için yerel C++20 motorları; `BoundedCache` (`300 sn` TTL) + `SingleFlight` model kataloğu, sayfalı `chats` CRUD & dallandırma, `projects.list_page`, `audio.limits` ve `research.cancel`.
  - HTTP’den bağımsız artımlı `SseDecoder`, `JspbDecoder`, sınırlı `lz4_compress` / `lz4_decompress`, `parse_retry_after_ms`, origin-sabitli HTTP & WebSocket motorları (`wp_transport_*`, `wp_ws_*`), özel `wp_allocator_t` ve `wp_transport_vtable_t`.
- **İsteğe Bağlı `browser-auth` Masaüstü Eklentileri:**
  - Profil keşfi (`list_profiles`), Chromium `Local State` & Firefox SQLite anlık çerez okuma (`extract_cookies`, `extract_cookies_from_profile`) ve loopback CDP canlı çerez çekimi (`cdp_extract_cookies`) C, Python, Rust ve Node.js için sunulur.
- **Yüksek Seviye Python SDK (`webai-provider`):**
  - Derlenmişse `webaiprovider._core` hızlandırmasını kullanan eşdeğer senkron (`WebAIProvider`) ve asenkron (`AsyncWebAIProvider`) API: `Chat` / `Message` / `Response` / `ResponseParts` (`ThinkingPart`, `ToolPart`, `TextPart`), `MessageOperation` (`wait_for()`, `OperationHooks`), `chat.move_to()`, `get_with_responses()`, tam `Project` & `project.attachments` CRUD, `flowevent` tabanlı `EventBus` / `AsyncEventBus`, `WebSearchTool` / `ImageGenerationTool` / `DeepResearchTool` (`start_research()`, `wait_research()`, `Artifact`) ve sıfır bağımlılıklı `provider.audio` konuşmayı metne çevirme ([Ses belgeleri][audio-docs]).

---

## Alt Seviye Transport ve Frame Çözücüler

Tüm bağlamalar origin-sınırlı istemci yapılandırması (`verify_tls`, `allow_private_ips`, zaman aşımları, proxy) ile bağımsız `SseDecoder` / `JspbDecoder` çözücüleri sunar. Python’da `provider.transport` (`HTTPTransport`, `HttpSession`, `TransportConfig`) yol doğrulaması, DNS sabitleme ve hesap başına hız sınırı izolasyonu sağlar; C’de `include/webaiprovider/transport.h` doğrudan `wp_transport_*`, `wp_ws_*` ve `wp_transport_vtable_t` erişimi verir.

Ayrıntılar için [05 · Hatalar, Transport ve Olaylar][events-docs] rehberine bakın.

---

## Güvenlik ve Çalışma Biçimi

- Tarayıcı kimlik bilgileri yalnızca yerel olarak okunur; hiçbir veri üçüncü taraf bir SiopeChat sunucusuna iletilmez.
- Çerez dosyalarını (`FileCredentialStore` atomik olarak `0o600` yazar) ve token’ları günlüklerden ve kaynak kontrolünden uzak tutun.
- İndiriciler yalnızca herkese açık hedeflere bağlanır, çözümlenen IP’yi sabitler ve yönlendirmeleri (`3xx`) reddeder.
- `HTTP 429` (`RateLimited`) veya `POST` mutasyonları kendiliğinden tekrarlanmaz; yeniden denemeden önce `message_submitted == false` / `RequestNotSentError` kontrol edin.

---

## Geliştirme ve Doğrulama

```bash
# Yerel C99 / C++20 derleme, testler ve çevrimdışı C99 benchmarkları
cmake --preset release && cmake --build --preset release
ctest --preset release --output-on-failure
./build/release/wp_benchmarks --quick

# Python biçim, statik denetim, testler ve paket kontrolü
ruff check .
ruff format --check .
python run_tests.py
python -m build --sdist --wheel && twine check dist/*

# Rust ve Node.js testleri
cargo test
npm test && npm --prefix bindings/nodejs/browser-auth test
```

Çevrimdışı saf C99 performans ve doğruluk paketi için [benchmarks/README.md][benchmarks-guide] kılavuzuna bakın.

---

## Bağımlılıklar ve Lisans

- **Yerel Çekirdek (`libwebaiprovider`):** C99/C++20, `libcurl` (curl-impersonate), OpenSSL/BoringSSL, `liblz4`, `yyjson`, `sqlite3` *(yalnızca isteğe bağlı masaüstü `browser_auth` için)*.
- **Python (`webai-provider`):** `curl-cffi`, `orjson`, `lz4`, `browser-cookie3`, [flowevent][flowevent-repo], [flowpipeline][flowpipeline-repo], [flowcoord][flowcoord-repo].

**GPL-3.0-only** ile lisanslanmıştır. Ayrıntılar için [LICENSE][license] ve [COPYRIGHT][copyright] dosyalarına bakın.

[ci-shield]: https://img.shields.io/github/actions/workflow/status/TahsinCr/webai-provider/ci.yml?branch=main&event=push&label=CI&style=for-the-badge&logo=github&logoColor=white
[pypi-shield]: https://img.shields.io/pypi/v/webai-provider?label=PyPI&style=for-the-badge&logo=pypi&logoColor=white
[native-shield]: https://img.shields.io/badge/Core-C99%20%2F%20C%2B%2B20-00599C.svg?style=for-the-badge&logo=c&logoColor=white
[python-shield]: https://img.shields.io/badge/Python-3.10%2B-3776AB.svg?style=for-the-badge&logo=python&logoColor=white
[license-shield]: https://img.shields.io/badge/license-GPL--3.0--only-blue.svg?style=for-the-badge
[sponsor-shield]: https://img.shields.io/badge/Sponsor-EA4AAA?style=for-the-badge&logo=githubsponsors&logoColor=white
[sponsor-url]: https://github.com/sponsors/TahsinCr
[ci-url]: https://github.com/TahsinCr/webai-provider/actions/workflows/ci.yml
[pypi-url]: https://pypi.org/project/webai-provider/
[python-url]: https://www.python.org/downloads/
[readme-en]: README.md
[readme-ru]: README-RU.md
[docs]: docs/tr/README.md
[docs-en]: docs/en/README.md
[arch-docs]: docs/architecture/native-core.md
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
[flowpipeline-repo]: https://github.com/TahsinCr/python-flowpipeline
[flowcoord-repo]: https://github.com/TahsinCr/python-flowcoord
