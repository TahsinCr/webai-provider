[← Önceki: 03 · Modeller ve Projeler](models-and-projects.md) · [Belge Haritası](README.md) · [Sonraki: 05 · Hatalar, Transport ve Olaylar →](events-transport-and-errors.md)

# 04 · Sağlayıcı Rehberleri

Dört bağlamanın tamamı (**C**, **Python**, **Rust**, **Node.js**) `src/core/providers/` altındaki yerel C++20 motorlarını paylaşarak ChatGPT, Claude, Gemini ve Grok’u tek sözleşmede birleştirir; ancak her platformun web protokolü çerez kuralları, dosya sınırları, dallandırma/taşıma desteği ve hata biçimleri açısından kendine özgü kısıtlar taşır.

---

## Konu Dizini

- [Özet Karşılaştırma](#özet-karşılaştırma)
- [ChatGPT](#chatgpt)
- [Claude](#claude)
- [Gemini](#gemini)
- [Grok](#grok)

---

## Özet Karşılaştırma

| Sağlayıcı | Sabit Origin | Öne Çıkan Yetenekler | Temel Protokol Notları |
| --- | --- | --- | --- |
| **ChatGPT** | `https://chatgpt.com` | `branch()`, Python `move_to(project \| None)` ve `memory_share=False` | Yerel C99 Sentinel PoW/FNV-1a/XOR (`wp_sentinel_*`); `browser-auth` CDP yakalama destekli. |
| **Claude** | `https://claude.ai` | Python `move_to(project)` *(çıkarma yok)* | `branch()` yok; sohbet başı maks. 20 dosya, 30 MiB, sıkı uzantı listesi; STT `4421` yedeği. |
| **Gemini** | `https://gemini.google.com` | `branch()`, Notebook tabanlı `projects` | `move_to()` yok; `OSID` + `__Secure-OSID` + `__Secure-1PSID` zorunlu; yönlendirmeyi reddeder; JSPB `)]}'\n\n` öneki. |
| **Grok** | `https://grok.com` | Python `move_to(project)` *(çıkarma yok)*, `assets.grok.com` | `branch()` yok; katı dosya sınırı (3 MiB/dosya, 10 MiB toplam); `CAP_EFFORT` yok; kota `RateLimited` verir. |

**C (`WP_PROVIDER_*`)**, **Rust (`ProviderType::*`)** ve **Node.js (`ProviderType.*`)** tarafında `Client`, `Account` üzerinden doğru motoru otomatik seçer. **Python** tarafında `WebAIProvider(account)` / `AsyncWebAIProvider(account)` da otomatik yönlendirme yapar; `memory_share=False` veya `GeminiDeepResearchTool` gibi platforma özel parametreler için doğrudan somut sınıfları (`ChatGPTWebAIProvider`, `AsyncGeminiWebAIProvider` vb.) içe aktarabilirsin. Araç matrisi için [06 · Araçlar ve Derin Araştırma](tools-and-deep-research.md) sayfasına bak.

[Yukarı dön](#konu-dizini)

---

## ChatGPT

- **Origin ve Kimlik Doğrulama:** `https://chatgpt.com` üzerinde `__Secure-next-auth.session-token` (veya `__Secure-authjs.session-token`) doğrular; `__Host-next-auth.csrf-token`, `oai-did`, `__cf_bm` ve `cf_clearance` çerezlerini destekler. `open()` sırasında `/api/auth/session` üzerinden `accessToken` alınır.
- **Yerel C99 Sentinel:** Proof-of-Work ve FNV-1a karma hesaplamaları (`wp_sentinel_fnv1a_utf8`, `wp_sentinel_solve_pow`) dört dilin tamamında doğrudan derlenmiş C99 üzerinde çalışır.
- **Akış Biçimi:** SSE (`text/event-stream`). Token deltaları, düşünme blokları, araç çağrıları ve alıntı keşfi gerçek zamanlı aktarılır.
- **Dallandırma ve Geçici Sohbet:** `chats.branch` desteklenir. Yapay zekâ görsel üretimi `temporary=True` sohbetlerde desteklenmez.
- **Dosya Limitleri:** İstem başına en fazla **10 dosya**; genel **512 MiB**, görseller **20 MiB**, elektronik tablolar **50 MiB**.
- **Python Somut Sınıf Ayrıcalıkları (`ChatGPTWebAIProvider` / `AsyncChatGPTWebAIProvider`):**
  - Ek kurucu parametreleri: `session: BrowserSession | None` (`cdp_url` desteğiyle), `client_factory`.
  - `projects.create(..., memory_share=False)` ile projeye özel yalıtılmış bellek.
  - `chat.move_to(proj_a)`, `chat.move_to(proj_b)` ve `chat.move_to(None)` (ana listeye çıkarma) tam destekli.
  - Tipli istisnalar: `ChatGPTError`, `ChatGPTAuthenticationError`, `SentinelCompatibilityError`.

[Yukarı dön](#konu-dizini)

---

## Claude

- **Origin ve Kimlik Doğrulama:** `https://claude.ai` üzerinde `sessionKey` zorunludur. `open()` sırasında `/api/bootstrap` üzerinden `"chat"` yetenekli organizasyon seçilir ve `(organization, catalog)` önbelleğe alınır.
- **Akış Biçimi:** SSE (`text/event-stream`). Eski (`web_search_tool_result`, `citations_delta`) ve güncel (`tool_result` / `citation_start_delta`) kaynak biçimlerinin ikisini de çözer.
- **Dallandırma ve Taşıma:** `branch()` desteklenmez (`WP_ERR_FEATURE_UNAVAILABLE` / `FeatureUnavailable`). Python’da atanmamış bir sohbeti projeye taşımak için `chat.move_to(project)` çalışır; projeler arası taşıma veya `move_to(None)` desteklenmez.
- **Başlık Kalıcılığı:** İlk mesaj gönderiminde taslak başlığı da iletilir, böylece akış kesilse bile sohbet başlığı korunur.
- **Dosya Limitleri:** Sohbet başına en fazla **20 dosya**, dosya başı **30 MiB**. İzinli uzantılar: `.pdf`, `.docx`, `.csv`, `.txt`, `.html`, `.htm`, `.odt`, `.rtf`, `.epub`, `.json`, `.xlsx`, `.png`, `.jpg`, `.jpeg`, `.gif`, `.webp`.
- **Tipli Python Hataları:** `ClaudeError`, `ClaudeCompatibilityError`, `ClaudeRequestNotSent`, `ClaudeStreamError`.

[Yukarı dön](#konu-dizini)

---

## Gemini

- **Origin ve Kimlik Doğrulama:** `https://gemini.google.com`. `__Secure-1PSID` yanında `OSID` ve `__Secure-OSID` zorunludur (STT için `SAPISID`, `SID`, `SIDCC`, `__Secure-1PSIDTS`/`CC` kullanılır). Süresi dolan çerezlerde Google oturum açma yönlendirmesi reddedilir (`WP_ERR_ACCOUNT_PAUSED` / `GeminiSignInRequired`). Python’da `RotateCookies` ile yenilenen çerezler `FileCredentialStore` dosyasına atomik geri yazılır.
- **Akış Biçimi:** **`")]}'\n\n"`** anti-XSSI öneki ve UTF-16 kod birimi sayımlı uzunluk önekleri (`length_includes_separator = true`) kullanan JSPB WebChannel/batchexecute akışı. C (`wp_jspb_decoder_create`), Rust (`JspbDecoder`), Node.js (`JspbDecoder`) ve Python (`JSPBFrameDecoder`) tüm surrogate çiftlerini doğru böler.
- **Notebook Tabanlı Projeler ve Dallandırma:** `projects`, Gemini Notebook’larına karşılık gelir (`notebooks` kurucu parametresi). `chats.branch` desteklenir; `chat.move_to(...)` yoktur.
- **Yalıtılmış Yüklemeler:** Dosya yükleme havuzu hesap çerezi göndermez ve yanıt çerezlerini yok sayar. İstem başı en fazla **10 dosya**, genel **100 MiB**, video **2 GiB**.
- **Çıktılar (Artifacts):** Görseller, satır içi Canvas belgeleri (`immersive_entry_chip`) ve kod çalıştırma dosyaları (`contribution.usercontent.google.com`) yakalanır.
- **Tipli Python Hataları:** `GeminiError`, `GeminiSignInRequired`, `GeminiGenerationRejected` *(sunucu sayısal `.code` alanı taşır)*, `GeminiNotFoundError`, `GeminiCompatibilityError`, `GeminiStreamError`.

[Yukarı dön](#konu-dizini)

---

## Grok

- **Origin ve Kimlik Doğrulama:** `https://grok.com` üzerinde `sso` (veya `sso-rw`) gereklidir.
- **Akış Biçimi:** Satır sonuyla ayrılmış JSON (**NDJSON**).
- **Modeller ve Efor:** `GrokModels` ve dinamik model keşfi desteklenir, ancak düşünme eforu seçimi (`CAP_EFFORT`) sunulmaz (`efforts` boştur).
- **Workspace, Taşıma ve Dallandırma:** `projects`, Grok Workspace’lerini yönetir; Python `chat.move_to(project)` desteklenir (projeden çıkarma/değiştirme yoktur). `chats.branch` desteklenmez.
- **Görseller ve Ekler:** `assets.grok.com` ve `generatedImageUrls` bağlantıları artifact olaylarına yansır. Sohbet başı en fazla **10 ek**, **dosya başı 3 MiB** ve **toplam 10 MiB** (Workspace içinde **20 MiB**). İzinli uzantılar: `.pdf`, `.txt`, `.md`, `.csv`, `.json`, `.doc`, `.docx`, `.ppt`, `.pptx`, `.xls`, `.xlsx`, `.xlsm`, `.odt`, `.ods`, `.odp`, `.rtf`.
- **Kotalar ve Hatalar:** Ayrı alt sınıf tanımlamaz; hız/kota sınırları `WP_ERR_RATE_LIMITED` / `RateLimited` (`retry_after` + `message_submitted`) ve `AccountPaused` olarak bildirilir.

[Yukarı dön](#konu-dizini)

---

[← Önceki: 03 · Modeller ve Projeler](models-and-projects.md) · **Sonraki:** [05 · Hatalar, Transport ve Olaylar →](events-transport-and-errors.md)
