[← Önceki: 05 · Olaylar, Transport ve Hatalar](events-transport-and-errors.md) · [Belge Haritası](README.md) · [Sonraki: 07 · Araçlar ve Derin Araştırma →](tools-and-deep-research.md)

# 06 · Hızlı API Başvuru Kartı

Günlük kullanımda başvurulan kurucular, koleksiyon işlemleri, akış olayları ve istisnalar. Kullanım akışları ve örnekler için [belge haritasına](README.md), paket kökünden dışa aktarılan adların tam listesi için [paket tanımına](../../webaiprovider/__init__.py) bak.

---

## Konu Dizini

- [Hesaplar ve Kimlik Depoları](#hesaplar-ve-kimlik-depoları)
- [Sağlayıcılar ve Yaşam Döngüsü](#sağlayıcılar-ve-yaşam-döngüsü)
- [Sohbetler ve Koleksiyon Sorguları](#sohbetler-ve-koleksiyon-sorguları)
- [Mesajlar, Ekler ve Yanıtlar](#mesajlar-ekler-ve-yanıtlar)
- [Araçlar ve Derin Araştırma](#araçlar-ve-derin-araştırma)
- [Akış Operasyonları, Olaylar ve Kancalar](#akış-operasyonları-olaylar-ve-kancalar)
- [Modeller ve Efor Seçimi](#modeller-ve-efor-seçimi)
- [Projeler ve Proje Ekleri](#projeler-ve-proje-ekleri)
- [Ses ve Konuşmayı Metne Çevirme](#ses-ve-konuşmayı-metne-çevirme)
- [Transport, Frame Çözücüler ve Zamanlama](#transport-frame-çözücüler-ve-zamanlama)
- [İstisnalar](#istisnalar)

---

## Hesaplar ve Kimlik Depoları

```python
from webaiprovider import (
    WebAIAccount,
    CredentialStore,
    FileCredentialStore,
    MemoryCredentialStore,
    WebAIProviderType,
)
```

- `WebAIProviderType`: `CHATGPT = "chatgpt"`, `CLAUDE = "claude"`, `GEMINI = "gemini"`, `GROK = "grok"` (`WebAIProviderType.parse(value)`).
- `WebAIAccount(id, provider, credentials, capabilities=(), metadata={}, name=None, is_active=True)`
  - `WebAIAccount.from_browser(provider, *, browser=None, profile=None, id=None, name=None) -> WebAIAccount`
  - `WebAIAccount.from_login(provider, *, browser=None, timeout=300.0, id=None, name=None) -> WebAIAccount`
  - `WebAIAccount.from_cookies(provider, cookies, *, id=None, name=None) -> WebAIAccount`
  - `WebAIAccount.default_browser() -> str | None`
  - `WebAIAccount.fingerprint_for(provider, data) -> str | None`
  - `account.session_fingerprint() -> str | None`
  - `account.same_session(other) -> bool`
  - `account.store() -> CredentialStore`
- `CredentialStore` *(Protocol)*: `load() -> dict`, `save(value: dict) -> None`, `exists() -> bool`, `delete() -> None`
- `FileCredentialStore(path)`: `save(value, *, ensure_ascii=False, newline=False)` *(maks. 1 MiB, atomik, `0o600`)*
- `MemoryCredentialStore(initial=None)`

[Yukarı dön](#konu-dizini)

---

## Sağlayıcılar ve Yaşam Döngüsü

| Sınıf | Kurucu İmzası |
| --- | --- |
| `WebAIProvider` / `AsyncWebAIProvider` | `(account, *, type=None, transport=None)` |
| `ChatGPTWebAIProvider` / `AsyncChatGPTWebAIProvider` | `(account, *, type=None, session: BrowserSession \| None = None, client_factory=None, transport=None)` |
| `ClaudeWebAIProvider` / `AsyncClaudeWebAIProvider` | `(account, *, type=None, transport=None)` |
| `GeminiWebAIProvider` | `(account, *, type=None, client_factory=None, notebooks: GeminiNotebooks \| None = None, transport=None)` |
| `AsyncGeminiWebAIProvider` | `(account, *, type=None, client_factory=None, notebooks: AsyncGeminiNotebooks \| None = None, transport=None)` |
| `GrokWebAIProvider` / `AsyncGrokWebAIProvider` | `(account, *, type=None, client_factory=None, transport=None)` |

`WebAIProvider(account)` ve `AsyncWebAIProvider(account)` hesap türüne göre somut sağlayıcıyı seçer. Sağlayıcıya özel tipleri ve seçenekleri IDE’de görmek için ilgili somut sınıfı doğrudan kullan. Örneğin `ChatGPTWebAIProvider` üzerinden açılan projelerde `memory_share` ayarlanabilir. Ayrıntılar [sağlayıcı rehberinde](provider-guides.md).

**Ortak Özellikler ve Metotlar (Async'te G/Ç çağrıları `await` edilir):**
- Özellikler: `id`, `type`, `account_id`, `provider`, `account`, `capabilities`, `opened`, `closing`, `closed`, `lifecycle_state`, `chats`, `projects`, `models`, `audio`, `events`, `hooks`, `transport`
- `open() -> Self`, `close() -> None` (`with` / `async with` destekli)
- `ask(prompt, *, model=None, attachments=None) -> Response`
- `authenticate() -> SessionStatus`, `session_status() -> SessionStatus`, `forget_session() -> SessionStatus` (`SessionStatus`, `SessionState`: `from webaiprovider.accounts.status import SessionState, SessionStatus`)
- `attachment_policy() -> dict | None`
- `upload_file(path) -> dict[str, Any]`, `conversation_attachment_count(conversation_id) -> int | None`
- `project_options(project_id=None) -> ProjectOptions`, `update_project(project: ProjectData) -> ProjectData`
- `LifecycleState`: `CREATED`, `OPENING`, `OPEN`, `OPEN_FAILED`, `CLOSING`, `CLOSED`, `CLOSE_FAILED`
- `Capability`: `CHAT`, `TEMPORARY`, `HISTORY`, `RENAME`, `DELETE`, `AUTH`, `ATTACHMENTS`, `RESOURCES`, `PROJECTS`, `PROJECT_CREATE`, `PROJECT_UPDATE`, `PROJECT_DELETE`, `PROJECT_MEMBERSHIP`, `MODELS`, `EFFORT`, `MESSAGE_EDIT`, `MESSAGE_RETRY`, `CHAT_BRANCH`, `WEB_SEARCH`, `IMAGE_GENERATION`, `DEEP_RESEARCH`, `TRANSCRIBE` *(Not: `EFFORT` yeteneği ChatGPT, Claude ve Gemini'de vardır; Grok'ta yoktur.)*

[Yukarı dön](#konu-dizini)

---

## Sohbetler ve Koleksiyon Sorguları

Uzak koleksiyonlar sağlayıcıdan kayıt getirir. Yanıtın `parts`, `sources` ve `artifacts` koleksiyonları eldeki yanıt verisini okur. Bir kaynağın veya çıktının listelenmesi, bağlı dosyanın indirildiği anlamına gelmez.

**Ortak koleksiyon sorguları:**
- `list(predicate=None, *, limit=50, **options) -> list[T]` *(yerel `Collection` ve `ModelsCollection`: varsayılan `limit=None`)*
- `get(item_id, /) -> T`
- `first(predicate=None, /, **options) -> T | None` · `last(...)` · `single(...)`
- `find(query, /, *, exact=False, startswith=False, endswith=False, single=False, last=False, **options) -> T | None`
- `search(query, /, *, exact=False, startswith=False, endswith=False, limit=None, **options) -> list[T]`

**`ChatsCollection` / `AsyncChatsCollection`:**
- `create(title="New Chat", *, project=None, temporary=False)`
- `get(item_id, /, *, include_projects=False, metadata_only=False)`
- `get_with_responses(item_id, /, *, limit=50, include_projects=False) -> tuple[Chat, list[Response]]`
- `list(predicate=None, *, limit=50, include_projects=False)`
- `update(chat, *, title=None)` · `delete(chat) -> None`

**`Chat` / `AsyncChat`:**
- `ask(prompt, *, model=None, attachments=None, tool=None, tool_timeout=None, **metadata)` *(Sync: `Response`, Async: `AsyncMessageOperation`)*
- `stream(prompt, *, model=None, attachments=None, tool=None, tool_timeout=None, **metadata)`
- `prepare() -> None` · `get(item_id) -> Response` · `rename(title)` · `delete()` · `download(target) -> bytes`
- `branch(message_id, *, title=None)` *(`ChatGPTChat`, `GeminiChat`)*
- `move_to(project)` *(`ChatGPTChat`: `Project | str | None`; `ClaudeChat`, `GrokChat`: `Project | str`)*

[Yukarı dön](#konu-dizini)

---

## Mesajlar, Ekler ve Yanıtlar

- **`Attachment`:** `Attachment(id, name, media_type=None, remote_url=None, *, path=None, content=None, mime_type=None, size=None, metadata=None)`, `from_path(path, *, name=None, mime_type=None)`, `from_bytes(data, name, *, mime_type=None)`, `from_text(text, name, *, mime_type="text/plain", id=None, metadata=None)`, `read_bytes() -> bytes`
- **`AttachmentPolicy`** (`webaiprovider.resources.message.attachment`) dosya ekleme sınırlarını temsil eder. Sağlayıcının genel API’sindeki `attachment_policy()` sözlük veya `None` döndürür.
- **`Attachments`:** `create(item, *, name=None, mime_type=None)`, `update(target, *, name=None, mime_type=None)`, `delete(target) -> bool`, `total_size -> int`
- **`Message` / `AsyncMessage`:** `(content="", *, role="user", id=None, remote_id=None, attachments=None, model=None, metadata=None, chat=None, response=None)` · `text`, `response`, `sources`, `artifacts`, `edit(new_content, *, model=None)`
- **`Response`:** `id`, `remote_id`, `text`, `parts -> ResponseParts` (`ThinkingPart`, `ToolPart`, `TextPart`), `message`, `model`, `sources`, `artifacts`, `research -> ResearchState | None`, `timing`, `metadata`, `chat`, `retry(*, model=None, **options)`, `branch(*, title=None)`, `start_research(*, timeout=None)`, `pause_research()`, `cancel_research()`, `wait_research(*, timeout=None)`
- **`Source`:** `(id, url, title="", snippet="", kind="web", cited=None, metadata={})`
- **`Artifact`:** `(id, kind, name, mime_type="application/octet-stream", size=None, download_url=None, content=None, metadata={})`, `read_bytes() -> bytes`, `read_text(encoding="utf-8") -> str`, `save(path) -> Path`, `files_from`
- **`TimingMetrics`:** `(started_at=0.0, first_token_at=None, completed_at=None, first_token_ms=None, duration_ms=0.0, metrics={})`
- **`ResponsesCollection` / `AsyncResponsesCollection`:** `create(message, *, model=None, attachments=None, tool=None, tool_timeout=None, **metadata)`, `edit(target, new_content, *, model=None, **options)`, `update(target, *, content=None, model=None, **options)`, `retry(target, *, model=None, **options)`, `list(predicate=None, *, limit=50, fresh=False)`, `delete(target)` *(yalnız yerel taslak)*

[Yukarı dön](#konu-dizini)

---

## Araçlar ve Derin Araştırma

Yetenek matrisi ve kullanım örnekleri için [07 · Araçlar ve Derin Araştırma](tools-and-deep-research.md) rehberine bak.

- **Araçlar (`from webaiprovider import ...`):** `Tool`, `WebSearchTool()`, `ImageGenerationTool()`, `DeepResearchTool(auto_start=False)`
- **Gemini Aracı (`from webaiprovider.providers.gemini import ...`):** `GeminiDeepResearchTool(auto_start=False, sources=DeepResearchSources.WEB)`, `DeepResearchSources` (`WEB`, `CHAT`, `WEB_AND_CHAT`)
- **Araştırma Modelleri (`from webaiprovider import ...`):** `ResearchStatus` (`PLANNING`, `WAITING_FOR_APPROVAL`, `RUNNING`, `PAUSED`, `COMPLETED`, `CANCELLED`, `FAILED`), `ResearchPlan(plan_id=None, title="", steps=(), countdown_seconds=None)`, `ResearchState(status, session_id=None, plan=None, conversation_id=None, message_id=None, metadata={})`

[Yukarı dön](#konu-dizini)

---

## Akış Operasyonları, Olaylar ve Kancalar

- **`MessageOperation` / `AsyncMessageOperation`:** `stream()`, `wait()`, `start()`, `wait_for(event_kind, *, timeout=None, after=None)`, `cancel()`, `state`, `response`, `hook_results`
- **`OperationState`:** `PENDING`, `PREPARING`, `SENDING`, `STREAMING`, `COMPLETED`, `FAILED`, `CANCELLED`
- **`OperationEvent` → `StreamEvent`:**
  - `THINKING_BEGIN` → `ThinkingBegin(part_id=None)`
  - `THINKING_DELTA` → `ThinkingDelta(delta="", part_id=None)`
  - `THINKING_REPLACE` → `ThinkingReplace(text="", part_id=None)`
  - `THINKING_END` → `ThinkingEnd(text="", part_id=None)`
  - `OUTPUT_BEGIN` → `OutputBegin(part_id=None)`
  - `OUTPUT_DELTA` → `OutputDelta(delta="", part_id=None)`
  - `OUTPUT_REPLACE` → `OutputReplace(text="", part_id=None)`
  - `OUTPUT_END` → `OutputEnd(text="", part_id=None)`
  - `TOOL_EVENT` → `ToolEvent(part_id=None, tool="", role="tool", text="", delta="", content_type=None, recipient=None, metadata={})`
  - `GENERATION_END` → `GenerationEnd()`
  - `VERIFICATION_BEGIN` → `VerificationBegin()`
  - `RESPONSE_PARTS_RESOLVED` → `ResponsePartsResolved(parts=())`
  - `SOURCE_DISCOVERED` → `SourceDiscovered(source=...)`
  - `ARTIFACT_DISCOVERED` → `ArtifactDiscovered(artifact=...)`
  - `RESEARCH_PLAN_READY` → `ResearchPlanReady(plan=..., state=...)`
  - `RESEARCH_PROGRESS` → `ResearchProgressEvent(status=..., message="", state=None)`
  - `STATUS_TERMINAL` → `TerminalStatus(status="completed", error=None)`
- **`OperationHooks` / `AsyncOperationHooks`:** `on(event_name, handler=None)`, `add(...)`, `before(...)`, `on_success(...)`, `on_error(...)`, `on_cancelled(...)`, `on_finally(...)`
- **`EventBus` / `AsyncEventBus`:** `subscribe(callback, *, event_filter=None, event_type=None, predicate=None, routing_key=None, once=False, times=None, replay=0)` · `EventFilter(event_type=None, predicate=None)` · `EventEnvelope`

[Yukarı dön](#konu-dizini)

---

## Modeller ve Efor Seçimi

- `Models`: `AUTO`, `LOW`, `MEDIUM`, `HIGH`
- `ModelsCollection` / `AsyncModelsCollection` *(varsayılan `ttl = 300.0` sn)*: `list`, `get`, `find`, `search`, `resolve(target) -> ModelSelection`, `refresh()`
- `ModelRef(provider, id, name="", *, efforts=EffortSet, rank=None, metadata={})`: `default_effort_id`, `select(effort=None) -> ModelSelection`
- `EffortRef(provider, model_id, id, name="", rank=None, metadata={})`
- `ModelSelection(model, effort=None)`
- Statik kataloglar: `ChatGPTModels`, `ClaudeModels`, `GeminiModels`, `GrokModels`

[Yukarı dön](#konu-dizini)

---

## Projeler ve Proje Ekleri

- **`ProjectsCollection` / `AsyncProjectsCollection`:** `create(title, *, instruction=None)` *(`ChatGPTProjectsCollection.create` ek: `memory_share=True`)*, `update(project, *, title=None, instruction=None)`, `delete(project)` + standart koleksiyon sorguları
- **`Project` / `AsyncProject`:** `id`, `remote_id`, `title`, `instruction` (`get()`, `edit(text)`, `clear()`), `chats`, `attachments`, `rename(title)`, `delete()`
- **`ProjectAttachments` / `AsyncProjectAttachments`:** `create(file_or_data, resource_type=None, *, name=None, mime_type=None, **options)`, `create_many(*items)`, `delete(attachment)`, `delete_many(*attachments)`, `download(attachment)`, `update(attachment, **options)` + standart sorgular

[Yukarı dön](#konu-dizini)

---

## Ses ve Konuşmayı Metne Çevirme

Sağlayıcı limitleri ve örnekler için [08 · Ses ve Konuşmayı Metne Çevirme](audio-and-transcription.md) rehberine bak.

- **`AudioCollection` / `AsyncAudioCollection`** (`provider.audio`; sağlayıcıya özel alt sınıflar: `ChatGPTAudio`/`AsyncChatGPTAudio`, `ClaudeAudio`/`AsyncClaudeAudio`, `GeminiAudio`/`AsyncGeminiAudio`, `GrokAudio`/`AsyncGrokAudio`):
  - `limits -> AudioLimits`
  - `inspect(audio, *, format=None, sample_rate=None, channels=None) -> AudioInfo`
  - `validate(audio, *, format=None, sample_rate=None, channels=None) -> AudioInfo`
  - `transcribe(audio, *, language=None, format=None, sample_rate=None, channels=None, timeout=None, **options) -> TranscriptionResult`
  - `transcribe_stream(chunks, *, language=None, format=AudioFormat.PCM16, sample_rate=None, channels=1, timeout=None, **options) -> Iterator[TranscriptionEvent]` / `AsyncIterator[TranscriptionEvent]`
  - `session(*, language=None, format=AudioFormat.PCM16, sample_rate=None, channels=1, timeout=None, **options) -> TranscriptionSession` / `AsyncTranscriptionSession`
- **Ses Tipleri ve Oturumlar:** `AudioFormat`, `AudioSource`, `AudioLimits`, `AudioInfo`, `TranscriptionEvent`, `TranscriptionEventType`, `TranscriptionResult`, `TranscriptionSession`, `AsyncTranscriptionSession`

[Yukarı dön](#konu-dizini)

---

## Transport, Frame Çözücüler ve Zamanlama

- **`webaiprovider.transport`:** `TransportConfig(timeout=(10.0, 50.0), max_response_bytes=67_108_864, max_stream_bytes=None)` *(toplam akış boyutu varsayılan olarak sınırsızdır)*, `HTTPTransport`, `AsyncHTTPTransport`, `HttpSession`, `AsyncHttpSession`, `Transport`, `AsyncTransport`, `TransportResponse`, `StreamResponse`, `AsyncStreamResponse`, `parse_retry_after`
- **`DownloadSource`** (`webaiprovider.transport.downloader`) indiricinin kullandığı kaynak tanımıdır. Kullanıcı kodunda indirme için `chat.download(artifact)` veya `project.attachments.download(attachment)` kullan.
- **`webaiprovider.transport.frames`:** `SSEFrameDecoder(*, max_event_bytes=2_000_000, max_data_lines=65_536, utf8_errors="replace")`, `SSEFrame`, `JSPBFrameDecoder(*, prefix="", max_frame_units=8_388_608, length_includes_separator=False)`
- **`webaiprovider.core.timing`:** `SendTiming(provider_id="unknown")`, `use_send_timing(timing)`, `current_send_timing()`

[Yukarı dön](#konu-dizini)

---

## İstisnalar

- **`from webaiprovider import ...`:**
  `WebAIProviderError`, `AccountPaused`, `AmbiguousMatchError`, `AudioValidationError`, `ChatRateLimit`, `ConfigurationError`, `ContentError`, `FeatureUnavailable`, `OperationCancelledError`, `ProfileError`, `PromptTooLong`, `RateLimited`, `RemoteNotFound`, `TranscriptionError`, `UnsupportedOperationError`
- **`from webaiprovider.errors import ...`:**
  Yukarıdakilere ek olarak `RequestNotSentError`, `StreamError`, `FrameDecodeError`, `AuthenticationError`, `CompatibilityError` ve tüm `Profile*` alt sınıfları (`ProfileNotFoundError`, `ProfileSessionNotFoundError`, `ProfileDependencyError`, `ProfilePermissionError`, `ProfileDatabaseError`, `ProfileKeyringError`, `ProfileDecryptionError`, `ProfileTimeoutError`, `ProfileInvalidResultError`).
- **Sağlayıcı modülleri:**
  - `webaiprovider` / `providers.chatgpt.errors`: `ChatGPTError`, `ChatGPTAuthenticationError`, `SentinelCompatibilityError`
  - `providers.claude.errors`: `ClaudeError`, `ClaudeCompatibilityError`, `ClaudeRequestNotSent`, `ClaudeStreamError`
  - `providers.gemini.errors`: `GeminiError`, `GeminiSignInRequired`, `GeminiGenerationRejected`, `GeminiNotFoundError`, `GeminiCompatibilityError`, `GeminiStreamError`
  - **Grok:** Özel bir alt sınıf tanımlamaz; ortak `WebAIProviderError`, `RateLimited` ve `AccountPaused` sınıflarını kullanır.

[Yukarı dön](#konu-dizini)

---

[← Önceki: 05 · Olaylar, Transport ve Hatalar](events-transport-and-errors.md) · [Belge Haritası](README.md) · [Sonraki: 07 · Araçlar ve Derin Araştırma →](tools-and-deep-research.md)
