[← Önceki: 08 · Çok Dilli API Başvuru Kartı](api-reference.md) · [Belge Haritası](README.md)

# 09 · Yerel Çekirdek Mimarisi (`v3.0.0`)

**WebAI Provider (`v3.0.0`)**; katı bir **C99 ABI sunan ortak C++20 yerel çekirdeği (`libwebaiprovider`)** etrafında yapılandırılmıştır. Üzerinde **C / C++20**, **Python** (`webai-provider`), **Rust** (`webaiprovider`) ve **Node.js** (`webaiprovider`) için tutarlı, bir kez öğrenilip tüm dillerde aynı şekilde kullanılabilen SDK katmanları yer alır; masaüstü tarayıcı çerezleri için ise `-DWP_BUILD_ADDONS` bayrağıyla ayrıştırılan isteğe bağlı **`browser-auth`** eklentileri bulunur.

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
├── Cargo.toml                    # Kök Rust çalışma alanı (`webaiprovider`, `webaiprovider-browser-auth`)
├── package.json / binding.gyp    # Kök Node.js paketi (`webaiprovider`) + Node-API C99 eklentisi
├── include/
│   └── webaiprovider/            # Saf C99 ABI (`abi.h`, `errors.h`, `types.h`, `transport.h`, `webaiprovider.h`, `browser_auth.h`) + C++20 RAII (`webaiprovider.hpp`)
├── src/
│   ├── core/                     # C++20 motoru + C99 Sentinel PoW (`libwebaiprovider`)
│   │   ├── concurrency/          # CancelToken, SingleFlight, LatestCoordinator, KeyedLimiter, BoundedCache, Pipeline
│   │   ├── frames/               # Sınırlı artımlı SSE ve UTF-16 tabanlı JSPB çözücüleri
│   │   ├── json/                 # Sıfır-kopya hedefli `yyjson` katmanı (`JsonDoc`, `JsonBuilder`)
│   │   ├── providers/            # Yerel C++20 sağlayıcı motorları (`chatgpt`, `claude`, `gemini`, `grok` + fabrika)
│   │   ├── transport/            # Origin sınırlı HTTP/2+TLS (`libcurl`), tekrar/hız sınırı kapısı, WebSocket istemcisi
│   │   └── sentinel/             # Bağımsız C99 FNV-1a / Base64 / XOR / PoW çözücüsü
│   └── browser_auth/             # İsteğe bağlı masaüstü SQLite/Anahtarlık/DPAPI + CDP çerez okuyucu (`-DWP_BUILD_ADDONS=OFF` ile mobilde dışlanır)
├── bindings/
│   ├── python/
│   │   ├── webaiprovider/        # Python senkron + asenkron SDK, EventBus ve C99 `_core.c` + `_native_bridge.py`
│   │   ├── browser-auth/         # İsteğe bağlı `webaiprovider-browser-auth` CPython C99 uzantısı
│   │   └── tests/                # Python birim ve isteğe bağlı canlı API test paketleri
│   ├── rust/
│   │   ├── webaiprovider/        # Tek crate senkron & motordan bağımsız asenkron Rust SDK + gömülü `sys` FFI (`lib.rs`, `sys.rs`, `client.rs`, `async_client.rs`, `stream.rs`)
│   │   ├── browser-auth/         # İsteğe bağlı senkron & asenkron `webaiprovider-browser-auth` crate’i
│   │   └── tests/                # Rust çalışma alanı entegrasyon testleri (`integration.rs`)
│   └── nodejs/
│       ├── webaiprovider/        # Saf C99 Node-API v8 bağlaması (`wp_napi.c`, `index.js`, `errors.js`, `index.d.ts`)
│       ├── browser-auth/         # İsteğe bağlı `@webaiprovider/browser-auth` Node-API paketi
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
3. **Python uyumluluğunu korur ve şeffaf biçimde hızlanır:** [`bindings/python/webaiprovider/`](../../bindings/python/webaiprovider/__init__.py) genel nesne modelini, tipli istisnalarını ve `EventBus` yapısını bozmadan sıcak yolları (SSE/JSPB çözümleme, LZ4, SHA-256 oturum parmak izi, `Retry-After` ayrıştırma, Sentinel hesabı ve isteğe bağlı çerez çıkarma) saf Python yedeğini koruyarak derlenmiş C99 uzantılarına (`_core`, `_native`) yönlendirir. `EventBus` yalnızca Python katmanında kalır; C++, Rust ve Node.js çekirdek dışı tutulur.
4. **Mobil ve sunucu derlemeleri için eklenti izolasyonu:** Yerel masaüstü tarayıcı SQLite, anahtarlık ve DPAPI kodları `libwebaiprovider` dışında [`src/browser_auth/browser_auth.cpp`](../../src/browser_auth/browser_auth.cpp) içinde ([`browser_auth.h`](../../include/webaiprovider/browser_auth.h) arkasında) tutulur. CMake `-DWP_BUILD_ADDONS=OFF` ile yapılandırıldığında SQLite ve masaüstü bağımlılıkları tamamen dışlanır; mobil uygulamalar (`WKWebView` / Android `WebView`) çerezleri doğrudan `wp_account_create()` içine aktarır.
5. **Ortak ağ motoru paylaşımı:** Loopback Chrome DevTools Protocol (CDP) WebSocket çerez aktarımı, eklenti içine ikinci bir WebSocket/async yığını çekmek yerine çekirdekteki `wp_ws_*` (`libcurl`) katmanını paylaşır.

[Yukarı dön](#konu-dizini)

---

## Yerel Eşzamanlılık ve Akış Kontrol Denkliği

Python tarafındaki (`flowcoord` / `flowpipeline`) eşzamanlılık ve akış garantileri `src/core/` içinde yerel C++20 bileşenleriyle birebir korunur:

| Python Bileşeni | Yerel C++20 Modülü (`src/core/`) | Korunan Garanti |
| :--- | :--- | :--- |
| `AsyncSingleFlight` | `concurrency/single_flight.hpp` | Aynı anahtarlı örtüşen işlemleri (ör. model kataloğu yenileme) tek uçuşta birleştirir; bir bekleyenin iptali yalnızca o bekleyeni çözer, ortak isteği yalnızca sıfır aktif bekleyen kalınca iptal eder |
| `AsyncLatestTaskCoordinator` | `concurrency/latest_coordinator.hpp` | Hızlı anahtar geçişlerinde önceki nesil çalışmayı monoton kira numarasıyla otomatik iptal eder |
| `AsyncKeyedConcurrencyLimiter` | `concurrency/keyed_limiter.hpp` | Anahtar bazlı sınırlı eşzamanlılık, RAII izinleri ve boşta kalan kovaların otomatik temizliği |
| `BoundedCache` | `concurrency/bounded_cache.hpp` | Giriş sayısı, bayt bütçesi ve monoton TTL ile sınırlı O(1) LRU bellek yönetimi |
| `Pipeline` / `AsyncPipeline` | `concurrency/pipeline.hpp` | İptal denetimli sıralı aşama yürütmesi ve kısa devreli `wp_error_t` aktarımı |
| `StateMachine` | `state_machine.hpp` / `.cpp` | İstemci yaşam döngüsü ve işlem durum geçişlerini senkron/asenkron yollarda tutarlı biçimde doğrular |

[Yukarı dön](#konu-dizini)

---

## Yerel Motor ve Dil Bağlamaları

- **C99 ve C++20 Çekirdeği (`src/core/`):** `libcurl` HTTP/2+TLS (`CURLSH*` havuzu, origin/yol/Host/SSRF DNS sabitleme politikası, transport bazlı hız sınırı bekleme süresi, `wp_ws_*` WebSocket istemcisi), `yyjson`, sınırlı LZ4 sıkıştırma, düşük kopyalı SSE & UTF-16 JSPB çözücüler, bağımsız C99 Sentinel çözücü ve yerel sağlayıcı motorlarını (`chatgpt`, `claude`, `gemini`, `grok` + fabrika) içerir. Çapraz derleme için `cmake/toolchains/android-ndk.cmake` ve `cmake/toolchains/ios.cmake` önayarları hazırdır.
- **CPython Köprüsü ([`bindings/python/webaiprovider/_core.c`](../../bindings/python/webaiprovider/_core.c)):** `webaiprovider.h` üzerinde GIL serbest bırakmalı bloklayıcı çağrılar, sayaç yönetimli `Runtime` / `Account` / `Client` / `CancelToken` / `SseDecoder` / `JspbDecoder` nesneleri ve `_native_bridge.py` içinde `CoreError` -> alan hatası dönüşümü sağlar.
- **Rust SDK ([`bindings/rust/webaiprovider/`](../../bindings/rust/webaiprovider/lib.rs)):** `webaiprovider::sys` FFI katmanını `Clone + Send + Sync` güvenli sarmalayıcılarla tek crate içinde birleştirir; hem senkron `Client` hem de harici runtime bağımlılığı olmadan `std::future::Future` tabanlı `AsyncClient` / `ChatStream` (`Drop` ile anında `CancelToken` iptali) sunar.
- **Node.js SDK ([`bindings/nodejs/webaiprovider/`](../../bindings/nodejs/webaiprovider/wp_napi.c)):** `libuv` işçi havuzunda çalışan saf C99 Node-API v8 bağlamasıdır (`napi_async_work` + akış olayları için `napi_threadsafe_function`) ve tam TypeScript tanımlarıyla (`index.d.ts`) gelir.
- **Masaüstü Eklentileri (`browser-auth`):** `libwebaiprovider_browser_auth` (`WP_BUILD_ADDONS=ON`) üzerine kuruludur; C, Python, Rust ve Node.js için Chromium `Local State` + Firefox `profiles.ini` keşfi, yalıtılmış SQLite çerez çıkarma (`v10`/`v11`/DPAPI çözme) ve CDP WebSocket aktarımını sağlar.

[Yukarı dön](#konu-dizini)

---

## Çok Dilli Yayın Hedefleri

- **Python (`PyPI`):** Kök `pyproject.toml` + `setup.py` üzerinden `webai-provider` (isteğe bağlı `_core` ve Sentinel `_native` uzantılarıyla); `bindings/python/browser-auth/` üzerinden `webaiprovider-browser-auth`.
- **Rust (`crates.io`):** Kök `Cargo.toml` çalışma alanı üzerinden `webaiprovider` (gömülü `sys` FFI dahil) ve `webaiprovider-browser-auth` (`bindings/rust/{webaiprovider,browser-auth}`).
- **Node.js (`npm`):** Kök `package.json` + `binding.gyp` üzerinden `webaiprovider`; `bindings/nodejs/browser-auth/` üzerinden `@webaiprovider/browser-auth`.

[Yukarı dön](#konu-dizini)

---

[← Önceki: 08 · Çok Dilli API Başvuru Kartı](api-reference.md) · [Belge Haritası](README.md)
