[← Önceki: 08 · Çok Dilli API Başvuru Kartı](api-reference.md) · [Belge Haritası](README.md)

# 09 · Yerel Çekirdek Mimarisi

**WebAI Provider**; katı bir **C99 ABI sunan ortak C++20 yerel çekirdeği (`libwebaiprovider`)** etrafında yapılandırılmıştır. Üzerinde **C / C++20**, **Python** (`webai-provider`), **Rust** (`webai-provider`) ve **Node.js** (`webai-provider`) için tam özellik denkliğine sahip, bir kez öğrenilip tüm dillerde aynı şekilde kullanılabilen ince SDK katmanları yer alır; masaüstü tarayıcı çerezleri ve etkileşimli giriş için ise `-DWP_BUILD_ADDONS` bayrağıyla ayrıştırılan isteğe bağlı **`browser-auth`** eklentileri bulunur.

---

## Konu Dizini

- [Depo Dizin Yapısı](#depo-dizin-yapısı)
- [Temel Tasarım Kuralları](#temel-tasarım-kuralları)
- [Yerel Eşzamanlılık ve Akış Kontrol Denkliği](#yerel-eşzamanlılık-ve-akış-kontrol-denkliği)
- [Yerel Motor ve Dil Bağlamaları](#yerel-motor-ve-dil-bağlamaları)
- [Çok Dilli Yayın Hedefleri](#çok-dilli-yayın-hedefleri)

---

## Depo Dizin Yapısı

```text
webapi-provider/
├── pyproject.toml / setup.py     # Kök Python paketi (`webai-provider`) + `_core` C99 köprüsü
├── Cargo.toml                    # Kök Rust çalışma alanı (`webai-provider`, `webai-provider-browser-auth`)
├── package.json / binding.gyp    # Kök Node.js paketi (`webai-provider`) + Node-API C99 eklentisi
├── include/
│   └── webaiprovider/            # Saf C99 ABI (`abi.h`, `errors.h`, `types.h`, `transport.h`, `webaiprovider.h`, `browser_auth.h`) + C++20 RAII (`webaiprovider.hpp`)
├── src/
│   ├── audio/                    # PCM16/WAV normalleştirme, S3 protobuf kodeği ve 4 sağlayıcı konuşma motoru
│   ├── concurrency/              # CancelToken, SingleFlight, LatestCoordinator, KeyedLimiter, BoundedCache, Pipeline
│   ├── frames/                   # Sınırlı artımlı SSE ve UTF-16 tabanlı JSPB çözücüleri
│   ├── json/                     # Sıfır-kopya hedefli `yyjson` katmanı (`JsonDoc`, `JsonBuilder`)
│   ├── providers/                # Yerel C++20 sağlayıcı motorları (`chatgpt`, `claude`, `gemini`, `grok` + fabrika)
│   ├── transport/                # Origin sınırlı HTTP/2+TLS (`libcurl`), tekrar/hız sınırı kapısı, WebSocket istemcisi
│   ├── sentinel/                 # C99 FNV-1a / Base64 / XOR / PoW çözücüsü ve C++20 Sentinel VM
│   └── browser_auth.cpp          # İsteğe bağlı masaüstü SQLite/Anahtarlık/DPAPI, CDP ve etkileşimli giriş (`-DWP_BUILD_ADDONS=OFF` ile mobilde dışlanır)
├── bindings/
│   ├── python/
│   │   ├── webaiprovider/        # İnce Python senkron/asenkron OOP cephesi + EventBus + `_native.py` ve C99 `_core.c`
│   │   ├── browser-auth/         # İsteğe bağlı `webaiprovider-browser-auth` CPython C99 uzantısı (`login_interactive` dahil)
│   │   └── tests/                # Python arayüz, sözleşme, tipleme ve isteğe bağlı canlı API test paketleri
│   ├── rust/
│   │   ├── webaiprovider/        # Tek crate senkron & motordan bağımsız asenkron Rust SDK + AudioStream + SentinelRuntime + `sys` FFI
│   │   ├── browser-auth/         # İsteğe bağlı senkron & asenkron `webai-provider-browser-auth` crate’i (`login_interactive`)
│   │   └── tests/                # Rust çalışma alanı entegrasyon testleri (`integration.rs`)
│   └── nodejs/
│       ├── webaiprovider/        # Saf C99 Node-API v8 bağlaması (`wp_napi.c`, `index.js`, `models.js`, `errors.js`, `index.d.ts`)
│       ├── browser-auth/         # İsteğe bağlı `@webai-provider/browser-auth` Node-API paketi (`loginInteractive`)
│       └── tests/                # Node.js test paketi (`webaiprovider.test.mjs`, `browser_auth.test.mjs`)
├── docs/
│   ├── en/                       # İngilizce çok dilli rehberler (`01`..`09`)
│   └── tr/                       # Türkçe çok dilli rehberler (`01`..`09`)
├── benchmarks/                   # Modüler saf C99 yerel benchmark paketi (`wp_benchmarks`)
├── fixtures/                     # Dilden bağımsız JSON/SSE/JSPB/NDJSON/auth/sentinel doğrulama vektörleri
├── cmake/                        # Derleyici/sanitizer/bağımlılık/çapraz derleme araç zincirleri (`android-ndk`, `ios`)
└── tests/                        # C99 ABI (`test_c_abi.c`), C++20 (`test_cpp_core.cpp`, `test_transport.cpp`, `test_providers.cpp`), Addon (`test_browser_auth.cpp`), Sentinel (`test_sentinel.c`)
```

[Yukarı dön](#konu-dizini)

---

## Temel Tasarım Kuralları

1. **C ABI tek bir dile göre bükülmez:** [include/webaiprovider/](../../include/webaiprovider/webaiprovider.h) opak tanıtıcılar (`handle`), ileriye uyumlu `uint32_t struct_size` alanları, çağıranın belirleyebildiği bellek ayırıcı kancaları (`wp_allocator_t`), geri çağırma tabanlı işbirlikli iptal (`wp_cancel_token_t`) ve standart `wp_<kaynak>_<eylem>` adlandırması kullanır.
2. **Bir kez öğren, her dilde doğal kullan:** `client -> chats / models / projects / audio / research` hiyerarşisi ve alan hata sınıfları (`RateLimited`, `ChatRateLimit`, `PromptTooLong`, `AccountPaused`, vb.) C99’dan C++20, Python, Rust, Node.js ve mobil hedeflere (Swift / Kotlin) kadar aynı kalır.
3. **Python tekrarsız, saf bir API cephesi olarak kalır:** [`bindings/python/webaiprovider/`](../../bindings/python/webaiprovider/__init__.py) genel nesne modelini, tipli istisnalarını ve `flowevent` tabanlı `EventBus` yapısını bozmadan korurken tüm ağ, protokol, Sentinel VM, ses/konuşma, derin araştırma ve ek dosya işlemlerini `_native.py` üzerinden doğrudan `_core` uzantısına devreder (saf Python protokol yedeği bulunmaz). `EventBus` yalnızca Python katmanında kalır; C++, Rust ve Node.js çekirdek dışı tutulur.
4. **Mobil ve sunucu derlemeleri için eklenti izolasyonu:** Yerel masaüstü tarayıcı SQLite, anahtarlık ve DPAPI kodları `libwebaiprovider` dışında [`src/browser_auth.cpp`](../../src/browser_auth.cpp) içinde ([`browser_auth.h`](../../include/webaiprovider/browser_auth.h) arkasında) tutulur. CMake `-DWP_BUILD_ADDONS=OFF` ile yapılandırıldığında SQLite ve masaüstü bağımlılıkları tamamen dışlanır; mobil uygulamalar (`WKWebView` / Android `WebView`) çerezleri doğrudan `wp_account_create()` içine aktarır.
5. **Ortak ağ motoru paylaşımı:** Loopback Chrome DevTools Protocol (CDP) WebSocket çerez aktarımı, eklenti içine ikinci bir WebSocket/async yığını çekmek yerine çekirdekteki `wp_ws_*` (`libcurl`) katmanını paylaşır.

[Yukarı dön](#konu-dizini)

---

## Yerel Eşzamanlılık ve Akış Kontrol Denkliği

Eşzamanlılık ilkelleri (`BoundedCache`, `KeyedLimiter`, `SingleFlight`, `LatestCoordinator`, `Pipeline`) doğrudan yerel C++20 içinde (`src/concurrency/`) yaşar; Python tarafında yalnızca `flowevent` (`EventBus`/`AsyncEventBus`) ve hafif stdlib yardımcıları tutulur (`flowcoord`, `flowpipeline` ve `orjson` kaldırıldı):

| Python Bileşeni | C++20 Modülü (`src/`) | Rol |
| :--- | :--- | :--- |
| `AsyncSingleFlight` | `concurrency/single_flight.hpp` | Örtüşen çağrıları birleştirir |
| `AsyncLatestTaskCoordinator` | `concurrency/latest_coordinator.hpp` | En güncel görevi korur |
| `AsyncKeyedConcurrencyLimiter` | `concurrency/keyed_limiter.hpp` | Anahtar bazlı eşzamanlılık sınırı |
| `BoundedCache` | `concurrency/bounded_cache.hpp` | Sınırlı O(1) LRU + TTL önbelleği |
| `Pipeline` / `AsyncPipeline` | `concurrency/pipeline.hpp` | İptal denetimli aşama yürütücüsü |
| `StateMachine` | `state_machine.hpp` / `.cpp` | İstemci ve işlem durum makinesi |

#### Korunan Eşzamanlılık Garantileri

- **`AsyncSingleFlight` (`concurrency/single_flight.hpp`):** Aynı anahtarlı örtüşen işlemleri (ör. model kataloğu yenileme) tek uçuşta birleştirir; bir bekleyenin iptali yalnızca o bekleyeni çözer, ortak isteği yalnızca sıfır aktif bekleyen kalınca iptal eder.
- **`AsyncLatestTaskCoordinator` (`concurrency/latest_coordinator.hpp`):** Hızlı anahtar geçişlerinde önceki nesil çalışmayı monoton kira numarasıyla otomatik iptal eder.
- **`AsyncKeyedConcurrencyLimiter` (`concurrency/keyed_limiter.hpp`):** Anahtar bazlı sınırlı eşzamanlılık, RAII izinleri ve boşta kalan kovaların otomatik temizliğini sağlar.
- **`BoundedCache` (`concurrency/bounded_cache.hpp`):** Giriş sayısı, bayt bütçesi ve monoton TTL ile sınırlı O(1) LRU bellek yönetimi uygular.
- **`Pipeline` / `AsyncPipeline` (`concurrency/pipeline.hpp`):** İptal denetimli sıralı aşama yürütmesi ve kısa devreli `wp_error_t` aktarımı sunar.
- **`StateMachine` (`state_machine.hpp` / `.cpp`):** İstemci yaşam döngüsü ve işlem durum geçişlerini senkron ile asenkron yollarda tutarlı biçimde doğrular.

[Yukarı dön](#konu-dizini)

---

## Yerel Motor ve Dil Bağlamaları

- **C99 ve C++20 Çekirdeği (`src/`):** Bloklamayan **A2 reaktörü** (`src/async/reactor.cpp`), birleşik işlem/akış motoru (`src/operation.cpp`, gözlemci tekrarı ve `CURLPAUSE_RECV` geri basınç), atomik kimlik bilgisi deposu (`src/store.cpp`, `0o600` + `O_NOFOLLOW`), Markdown/ayrıntı çıkarıcıları (`src/details.cpp`), `libcurl` HTTP/2+TLS (`CURLSH*` havuzu, origin/yol/Host/SSRF DNS sabitleme politikası, transport bazlı hız sınırı bekleme süresi, `wp_ws_*` WebSocket istemcisi), `yyjson`, sınırlı LZ4 sıkıştırma, düşük kopyalı SSE & UTF-16 JSPB çözücüler, C99 Sentinel çözücü ve C++20 Sentinel VM, ses normalleştirme ile S3/Realtime/Whisper/LiveKit konuşma motorları (`src/audio/`) ve yerel sağlayıcı motorlarını (`chatgpt`, `claude`, `gemini`, `grok` + fabrika) içerir. Çapraz derleme için `cmake/toolchains/android-ndk.cmake` ve `cmake/toolchains/ios.cmake` önayarları hazırdır.
- **CPython Köprüsü ([`bindings/python/webaiprovider/_core.c`](../../bindings/python/webaiprovider/_core.c)):** `webaiprovider.h` üzerinde `PyReactorType`, `PyStoreType`, `PyOperationType`, 30 `Client.*_async` giriş noktası ve `AudioStream.*_async` sunar. `_async_reactor.py` A2 reaktörünü `asyncio` döngüsüne (`loop.add_reader` / `add_writer`) istek başına sıfır ek OS thread ile bağlar; senkron `WebAIProvider` ise `asyncio` yüklemeden doğrudan çağıran thread üzerinde çalışır.
- **Rust SDK ([`bindings/rust/webaiprovider/`](../../bindings/rust/webaiprovider/lib.rs)):** Sıfır harici crate bağımlı çalışma alanı; `webaiprovider::sys` FFI katmanını `Clone + Send + Sync` tutamaçlarla, mühürlü yetenek trait'leri üzerinde birleşik `WebAIProvider<P>` / `AsyncWebAIProvider<P>`, statik tipli sağlayıcı modelleri, bağımsız `EventBus`, C99 tabanlı `store` ve `operation`, paylaşımlı C A2 `Reactor` (`Reactor::shared()`), `Audio` / `AsyncAudio` ve `SentinelRuntime` ile sunar.
- **Node.js SDK ([`bindings/nodejs/webaiprovider/`](../../bindings/nodejs/webaiprovider/wp_napi.c)):** Her `napi_env` için yerel **libuv A2 harici reaktörü** (`uv_poll_init_socket` + `uv_timer_t` + `unref`'li `uv_async_t`, `HandleScope`/`CallbackScope` mikro-görev kontrolü, HTTP istek başına sıfır ek OS thread) uygulayan saf C99 Node-API v8 bağlamasıdır. Birleşik `WebAIProvider<P>` ve somut alt sınıflar (public `Client` kaldırıldı), statik tipli modeller, bağımsız `EventBus` (`ErrorPolicy`), C99 tabanlı `store` (`0o600` + `O_NOFOLLOW`), C99 `inspect()` destekli `Audio`, `SentinelRuntime` ve sıkı TypeScript tanımlarıyla (`index.d.ts`, `events.d.ts`, `providers/*.d.ts`) gelir.
- **Masaüstü Eklentileri (`browser-auth`):** `libwebaiprovider_browser_auth` (`WP_BUILD_ADDONS=ON`) üzerine kuruludur; C, Python, Rust ve Node.js için Chromium `Local State` + Firefox `profiles.ini` keşfi, yalıtılmış SQLite çerez çıkarma (`v10`/`v11`/DPAPI çözme), CDP WebSocket aktarımı ve etkileşimli tarayıcı girişi (`login_interactive`) sağlar.

[Yukarı dön](#konu-dizini)

---

## Çok Dilli Yayın Hedefleri

- **Python (`PyPI`):** Kök `pyproject.toml` + `setup.py` üzerinden `webai-provider` (isteğe bağlı `_core` ve Sentinel `_native` uzantılarıyla); `bindings/python/browser-auth/` üzerinden `webaiprovider-browser-auth` (`webai-provider[browser-auth]` eklentisi olarak).
- **Rust (`crates.io`):** Kök `Cargo.toml` çalışma alanı üzerinden `webai-provider` (`webaiprovider` + gömülü `sys` FFI dahil) ve `webai-provider-browser-auth` (`bindings/rust/{webaiprovider,browser-auth}`).
- **Node.js (`npm`):** Kök `package.json` + `binding.gyp` üzerinden `webai-provider`; `bindings/nodejs/browser-auth/` üzerinden `@webai-provider/browser-auth`.

[Yukarı dön](#konu-dizini)

---

[← Önceki: 08 · Çok Dilli API Başvuru Kartı](api-reference.md) · [Belge Haritası](README.md)
