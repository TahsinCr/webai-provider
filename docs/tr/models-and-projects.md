[← Önceki: 02 · Sohbetler, Yanıtlar ve Akış](chats-and-streaming.md) · [Belge Haritası](README.md) · [Sonraki: 04 · Sağlayıcı Rehberleri →](provider-guides.md)

# 03 · Modeller, Efor Seçimi ve Projeler

Bu rehber **C**, **Python**, **Rust** ve **Node.js** üzerinde hesap modellerini keşfetmeyi, 300 saniyelik katalog önbelleğini yönetmeyi (`force_refresh`), düşünme eforu seçmeyi ve projelerle çalışmayı açıklar.

---

## Konu Dizini

- [Model Keşfi ve Önbellek Yenileme (`C` → `Python` → `Rust` → `Node.js`)](#model-keşfi-ve-önbellek-yenileme-c--python--rust--nodejs)
  - [`MODEL_CATALOG_TTL = 300.0` ve SingleFlight Önbellek Davranışı](#model_catalog_ttl--3000-ve-singleflight-önbellek-davranışı)
- [Python Yüksek Seviye Model ve Efor Seçimi](#python-yüksek-seviye-model-ve-efor-seçimi)
  - [`Models` Katmanları (`AUTO`, `LOW`, `MEDIUM`, `HIGH`) ve `model.select()`](#models-katmanları-auto-low-medium-high-ve-modelselect)
  - [Statik Kataloglar (`ChatGPTModels`, `ClaudeModels`, `GeminiModels`, `GrokModels`)](#statik-kataloglar-chatgptmodels-claudemodels-geminimodels-grokmodels)
- [Projeler, Workspace’ler ve Notebook’lar (`C` → `Python` → `Rust` → `Node.js`)](#projeler-workspaceler-ve-notebooklar-c--python--rust--nodejs)
- [Python Tam Proje Yönetimi, Talimatlar ve Ekler](#python-tam-proje-yönetimi-talimatlar-ve-ekler)
  - [Proje Oluşturma, Güncelleme ve Silme](#proje-oluşturma-güncelleme-ve-silme)
  - [`Project` Talimatları ve Proje Sohbetleri](#project-talimatları-ve-proje-sohbetleri)
  - [Proje Ekleri (`project.attachments`)](#proje-ekleri-projectattachments)

---

## Model Keşfi ve Önbellek Yenileme (`C` → `Python` → `Rust` → `Node.js`)

İstemci/oturum açıldığında hesabın model kataloğu tekil uçuş (single-flight) eşgüdümüyle önbelleğe alınır. Önbelleği atlayıp sunucudan güncel listeyi çekmek için `force_refresh` (`1` / `True` / `true`) geçebilir, seçilen `model` ve varsa `effort` değerini gönderim seçeneklerine verebilirsin.

### 1. C (`C99 ABI`)

```c
wp_owned_str_t models_json = {0};
/* force_refresh = 0 önbellekten okur; 1 sunucudan zorla yeniler */
if (wp_models_list(client, 0, &models_json, &err) == WP_OK) {
    printf("Modeller JSON: %.*s\n", (int)models_json.len, models_json.data);
    wp_owned_str_free(&models_json);
}

wp_chat_send_options_t send_opts;
wp_chat_send_options_init(&send_opts);
send_opts.prompt = WP_STR_LIT("C ve Rust bellek modellerini karşılaştır.");
send_opts.model = WP_STR_LIT("gpt-5");
send_opts.effort = WP_STR_LIT("high");
```

### 2. Python (`webai-provider`)

```python
from webaiprovider import ChatGPTWebAIProvider, Models, WebAIAccount, WebAIProviderType

account = WebAIAccount.from_browser(WebAIProviderType.CHATGPT)
with ChatGPTWebAIProvider(account) as provider:
    for model in provider.models.list():
        efforts = [e.id for e in model.efforts.list()]
        print(f"{model.id} ({model.name}) -> efforts={efforts}, default={model.default_effort_id}")

    fresh_models = provider.models.refresh()
    thinking = provider.models.find("thinking")
    selection = thinking if thinking else Models.AUTO

    chat = provider.chats.create("Analiz")
    print(chat.ask("Temel farkları özetle.", model=selection).text)
```

### 3. Rust (`webai-provider`)

```rust
use webaiprovider::{AsyncChatSendOptions, ChatSendOptions, Client};

// Senkron (`Client`):
let models_json = client.models().list(false)?; // true = zorunlu yenileme
println!("Modeller: {models_json}");

let mut send_opts = ChatSendOptions::default();
send_opts.model = Some("gpt-5");
send_opts.effort = Some("high");

// Asenkron (`AsyncClient`) — `.await` dışında aynı imza:
// let models_json = async_client.models().list(false).await?;
// let async_opts = AsyncChatSendOptions::from(&send_opts);
```

### 4. Node.js (`webai-provider`)

```js
const modelsJson = await client.models.list(false); // true = zorunlu yenileme
console.log("Modeller:", modelsJson);

for await (const ev of client.chats.stream("Modelleri karşılaştır.", {
  model: "gpt-5",
  effort: "high",
})) {
  /* olayları işle */
}
```

### `MODEL_CATALOG_TTL = 300.0` ve SingleFlight Önbellek Davranışı

Hem yerel C++20 çekirdekte (`BoundedCache` + `SingleFlight`) hem Python’da (`ModelsCollection` / `AsyncModelsCollection`) model kataloğu **`300` saniye (`MODEL_CATALOG_TTL = 300.0`)** yaşam süresine sahiptir:

- 300 saniye içinde sorgular doğrudan bellek içi atomik anlık görüntüden döner (boş sonuçlar da bu pencerede saklanır).
- Süre dolduğunda eşzamanlı gelen tüm istekler yinelenmek yerine **tek bir ağ yenilemesini** paylaşır.
- `force_refresh` (`wp_models_list(..., 1, ...)`, `provider.models.refresh()`, `models.list(true)`) veya Python `authenticate()` / `forget_session()` önbelleği anında temizler.

[Yukarı dön](#konu-dizini)

---

## Python Yüksek Seviye Model ve Efor Seçimi

### `Models` Katmanları (`AUTO`, `LOW`, `MEDIUM`, `HIGH`) ve `model.select()`

Python’da `ask()`, `responses.create()`, `edit()` ve `retry()` üzerindeki `model=` parametresi beş biçimi kabul eder (`Models`, `str`, `ModelRef`, `EffortRef`, `ModelSelection`):

1. **Doğrudan `model=` olarak:** `Models.AUTO` (varsayılan), `Models.LOW` (en hafif/hızlı), `Models.MEDIUM` (dengeli), `Models.HIGH` (en yetkin).
2. **Model üzerinde efor seçimi (`model_ref.select(effort)`):** `model_ref.select(Models.HIGH)` veya `model_ref.select("extended")` bir `ModelSelection` döndürür; `None` / `"auto"` varsayılan eforu korur. Doğrudan `EffortRef` verildiğinde `SelectionResolver` üst modeli ve eforu otomatik çözer. *(Not: Grok’ta `EFFORT` yeteneği yoktur; `efforts` boştur.)*

### Statik Kataloglar (`ChatGPTModels`, `ClaudeModels`, `GeminiModels`, `GrokModels`)

IDE otomatik tamamlama için statik kataloglar `.list()`, `.get()`, `.find()`, `.search()`, `.contains()` ve `Catalog["id"]` sunar:

```python
from webaiprovider import ChatGPTModels, GeminiModels, Models

sel1 = ChatGPTModels.get("gpt-6-thinking").select("extended")
sel2 = GeminiModels["gemini-neon"].select(Models.HIGH)
```

Hesap aboneliği ve sunucu kataloğu çalışma zamanında değişebileceğinden `provider.models.list()` / `refresh()` her zaman yetkili kaynaktır.

[Yukarı dön](#konu-dizini)

---

## Projeler, Workspace’ler ve Notebook’lar (`C` → `Python` → `Rust` → `Node.js`)

Projeler (**ChatGPT Projects**, **Claude Projects**, **Gemini Notebooks**, **Grok Workspaces**) ortak talimat ve dosya ekleriyle sohbetleri gruplar. **C**, **Rust** ve **Node.js** sayfalı proje listeleme sunar; oluşturma, güncelleme, silme ve ek yönetimi **Python SDK**’da yer alır.

### 1. C (`C99 ABI`)

```c
wp_owned_str_t projects_json = {0};
if (wp_projects_list_page(client, WP_STR_LIT(""), 20, &projects_json, &err) == WP_OK) {
    printf("Projeler JSON: %.*s\n", (int)projects_json.len, projects_json.data);
    wp_owned_str_free(&projects_json);
}
```

### 2. Python (`webai-provider`)

```python
for proj in provider.projects.list(limit=20):
    print(proj.id, proj.title)
```

### 3. Rust (`webai-provider`)

```rust
let projects_json = client.projects().list_page(None, 20)?;
// Veya asenkron (`AsyncClient`):
// let projects_json = async_client.projects().list_page(None, 20).await?;
println!("Projeler: {projects_json}");
```

### 4. Node.js (`webai-provider`)

```js
const projectsJson = await client.projects.listPage("", 20);
console.log("Projeler:", projectsJson);
```

[Yukarı dön](#konu-dizini)

---

## Python Tam Proje Yönetimi, Talimatlar ve Ekler

### Proje Oluşturma, Güncelleme ve Silme

- **`projects.create(title, *, instruction=None)`:** Yeni proje açar. *(ChatGPT’de hesap belleğinden yalıtmak için `memory_share=False` verilebilir.)*
- **`projects.update(project, *, title=None, instruction=None)`:** Yalnızca `None` olmayan alanları `project_lock` altında günceller; talimatları temizlemek için `instruction=""` kullan.
- **`projects.delete(project)`:** Projeyi uzaktan siler.

### `Project` Talimatları ve Proje Sohbetleri

- `project.rename(title)` ve `project.delete()`: Proje nesnesi üzerinden kısa yollar.
- `project.instruction`: `.get() -> str`, `.edit(text: str) -> str`, `.clear() -> None` (`edit("")`).
- `project.chats`: Proje içindeki sohbetlere kapsamlı tam `RemoteCollection`.

```python
with ClaudeWebAIProvider(account) as provider:
    project = provider.projects.create("Backend", instruction="Python 3.10+ tip ipuçları kullan.")
    chat = provider.chats.create("Modül bölme", project=project)
    chat.ask("auth.py dosyasını odaklı yardımcılara ayır.")
```

### Proje Ekleri (`project.attachments`)

| Metot | Temel Girdi | İşlev |
| --- | --- | --- |
| `create` | `file_or_data`, `resource_type=None` | Dosya, metin veya `Attachment` ekler |
| `create_many` | `*items` | Birden çok öğeyi toplu yükler |
| `list` / `get` | standart sorgu parametreleri | Projedeki ekleri getirir |
| `download` | `attachment` | Uzak kaynağı indirir veya yerel taslağı okur |
| `delete` / `delete_many` | `attachment` / `*attachments` | Uzak proje eklerini siler |
| `update` | `attachment`, `**options` | Gönderilmemiş yerel taslağı günceller |

- **`create(file_or_data, resource_type=None, *, name=None, mime_type=None, **options)`:** `Path`/dosya yolu (`resource_type="file"`), metin (`"text"`) veya `Attachment` kabul eder; ham `bytes` girdileri `UnsupportedOperationError` ile reddedilir.
- **`create_many(*items)`:** Birden çok ek yükler (ChatGPT’de en fazla 2 eşzamanlı yükleme; hatada kısmi yüklemeleri geri alır).
- **`download(attachment)`:** Uzak kaynakları SSRF sabitlemesiyle indirir veya gönderilmemiş yerel taslaktan baytları okur.
- **`update(attachment, **options)`:** Yalnızca gönderilmemiş yerel proje taslaklarında çalışır.

### Çok Dilli Yerel Eşitlik (`C` → `Rust` → `Node.js`)

Proje CRUD, proje seçenekleri, projedeki sohbetleri listeleme ve proje ekleri C, Rust ve Node.js katmanlarında da doğrudan sunulur:

- **C (`C99 ABI`):** `wp_projects_{list_page,list_chats,options,get,create,update,delete}` ve `wp_projects_attachments_{list,upload,delete}`
- **Rust (`webai-provider`):** `projects().{list_projects,list_chats,options,get,create,update,delete,list_attachments,upload_attachment,delete_attachment}` (senkron `Client` ve `AsyncClient`)
- **Node.js (`webai-provider`):** `provider.projects.{list,listChats,options,get,create,update,delete,listAttachments,uploadAttachment,deleteAttachment}` ile `project.listChats()` / `project.attachments.*`

[Yukarı dön](#konu-dizini)

---

[← Önceki: 02 · Sohbetler, Yanıtlar ve Akış](chats-and-streaming.md) · **Sonraki:** [04 · Sağlayıcı Rehberleri →](provider-guides.md)
