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

[English][readme-en] | [Türkçe][readme-tr] | **Русский**

# WebAI Provider

[Репозиторий][repository] · [История изменений][changelog] · [Последний релиз][releases] · [Документация][docs] · [Архитектура][arch-docs] · [Лицензия GPL-3.0][license]

**Единое нативное ядро (`libwebaiprovider`) для веб-сессий ChatGPT, Claude, Gemini и Grok на C/C++20, Python, Rust и Node.js.**

Не переписывайте хрупкие веб-протоколы отдельно под каждый язык. WebAI Provider объединяет высокопроизводительное **нативное ядро C++20 с чистым C99 ABI** и согласованные SDK для **C/C++20**, **Python** (async и blocking), **Rust** (sync и независимый от рантайма async) и **Node.js** (N-API v8 + TypeScript), а также опциональные десктопные модули **`browser-auth`** для локального чтения cookies и CDP.

> **Примечание:** WebAI Provider — независимая клиентская библиотека для веб-чатов ИИ. Доступные модели, функции и лимиты использования зависят от вашей веб-подписки и уровня аккаунта у провайдера. Запросы к ChatGPT и Claude расходуют единую квоту аккаунта, тогда как у Gemini действует отдельная веб-квота. Веб-сайты и закрытые протоколы провайдеров могут меняться без предупреждения. Проект не связан с OpenAI, Anthropic, Google или xAI.

[Пакеты и SDK][packages] · [Установка и сборка][install] · [Быстрый старт][quick-start] · [Архитектура][architecture] · [Безопасность][security] · [Разработка][development] · [Зависимости][dependencies]

---

## Пакеты и SDK

Все четыре языка опираются на единый C99 ABI и ядро `libwebaiprovider`. Десктопные модули **browser-auth** поставляются отдельно, поэтому мобильные и серверные сборки (`WP_BUILD_ADDONS=OFF`) не имеют зависимостей от локальных браузеров и баз cookies.

| Язык | Основной пакет | Десктопный модуль `browser-auth` | Среда / стандарт |
| --- | --- | --- | --- |
| **C / C++20** | `libwebaiprovider` *(CMake static/shared)* | `libwebaiprovider_browser_auth` | C99 ABI / C++20 |
| **Python** | [`webai-provider`][pypi-url] *(PyPI)* | [`webaiprovider-browser-auth`][pypi-auth-url] *(PyPI)* | Python 3.10+ (sync и `asyncio`) |
| **Rust** | [`webai-provider`][cargo-url] *(crates.io)* | [`webai-provider-browser-auth`][cargo-auth-url] | Rust 2021 (sync и runtime-agnostic async) |
| **Node.js** | [`webai-provider`][npm-url] *(npm)* | [`@webai-provider/browser-auth`][npm-auth-url] | Node.js 18+ (N-API v8 + TypeScript) |

> **[Документация (EN)][docs]** · **[Документация (TR)][docs-tr]** — установка и сборка, стриминг, модели, проекты, [инструменты и Deep Research][tools-docs], [распознавание речи][audio-docs] и справочник API для **C, Python, Rust и Node.js**.

---

> **Фактические лимиты аудио ChatGPT (2026-12-22, живая речь 16 кГц моно PCM16):** Поток `4.50 MiB` (`147.46 с`) принимается на `push` (`230` partial), но завершается ошибкой `finish` на `29.18 с` (`WP_ERR_TRANSCRIPTION` / `302`); фраза `35.00 с` в реальном времени успешно завершилась финальной транскрипцией (`30 с` — ориентир конфигурации клиента, а не жесткая отсечка сервера); TTL сессии составляет `~300 с` (`session.expires_at_ms` `+299.85 с`) без проактивного события истечения в простое — вызов `finish` после истечения возвращает `WP_ERR_TRANSCRIPTION` (`"Dictation session ... was not found."`).

## Установка и сборка

### 1. C / C++20 (CMake)

```bash
cmake --preset release
cmake --build --preset release

# Исключить опциональные десктопные модули browser-auth для Android/iOS или серверов:
cmake -B build/mobile -DWP_BUILD_ADDONS=OFF -DWP_BUILD_BENCHMARKS=OFF -DWP_BUILD_TESTS=OFF
```

### 2. Python

```bash
pip install webai-provider
# Опциональный десктопный модуль извлечения профилей и cookies:
pip install "webai-provider[browser-auth]"
```

### 3. Rust

```bash
cargo add webai-provider
# Опциональный крейт для чтения cookies и CDP на десктопе:
cargo add webai-provider-browser-auth
```

### 4. Node.js

Поставляется с готовыми N-API сборками для `linux-x64`, `linux-arm64`, `darwin-arm64`, `darwin-x64` и `win32-x64` (с автоматическим откатом на сборку CMake из исходников):

```bash
npm install webai-provider
# Опциональный десктопный модуль чтения cookies и CDP:
npm install @webai-provider/browser-auth
```

---

## Быстрый старт

> Все примеры **browser-auth** ниже автоматически извлекают cookies из **браузера и профиля по умолчанию вашей ОС**, если браузер/профиль не указаны. Вызовите `list_profiles` / `Account.listProfiles`, чтобы получить список найденных профилей, и передайте `browser` (например, `"chrome"`, `"firefox"`, `"edge"`, `"brave"`) и/или `profile` для выбора конкретного профиля. На headless-серверах, мобильных устройствах (`WP_BUILD_ADDONS=OFF`) или при блокировке расшифровки с диска (например, Windows `v20` App-Bound Encryption) используйте `from_login`, `from_cdp`, `from_store` либо прямую передачу через `from_cookies`.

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
    return 0; /* 0 = продолжить; не 0 = прервать (WP_ERR_CANCELLED) */
}

int main(void) {
    wp_error_t err;
    wp_error_init(&err);

    wp_runtime_options_t rt_opts;
    wp_runtime_options_init(&rt_opts);
    wp_runtime_t *rt = NULL;
    wp_runtime_create(&rt_opts, &rt, &err);

    /* Опционально: просмотр найденных профилей (items[i].browser, items[i].id, items[i].name) */
    wp_browser_profile_list_t profiles = {0};
    wp_browser_list_profiles(WP_STR_LIT(""), NULL, &profiles, &err);
    wp_browser_profile_list_free(&profiles);

    /* Пустые значения выбирают браузер и профиль по умолчанию; передайте, например,
       WP_STR_LIT("firefox"), WP_STR_LIT("default-release") для выбора вручную. */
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
    send_opts.prompt = WP_STR_LIT("Привет!");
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

### Python (`AsyncWebAIProvider` и `WebAIProvider`)

```python
import asyncio
from webaiprovider import AsyncChatGPTWebAIProvider, OutputDelta, WebAIAccount, WebAIProviderType


async def main() -> None:
    # Опционально: список профилей; без аргументов используется браузер и профиль по умолчанию
    _profiles = WebAIAccount.list_profiles()
    account = WebAIAccount.from_browser(WebAIProviderType.CHATGPT)
    # Или выберите браузер и профиль явно:
    # account = WebAIAccount.from_browser(WebAIProviderType.CHATGPT, browser="firefox", profile="default-release")

    async with AsyncChatGPTWebAIProvider(account) as provider:
        models = await provider.models.list()
        chat = await provider.chats.create("Быстрый старт")
        operation = chat.responses.create("Привет!", model=models[0])

        async for event in operation.stream():
            if isinstance(event, OutputDelta):
                print(event.delta, end="", flush=True)


asyncio.run(main())
```

В блокирующем режиме `ChatGPTWebAIProvider(account)` выполняется напрямую в вызывающем потоке без фонового цикла событий.

### Rust (`webai-provider` + `webai-provider-browser-auth`)

```rust
use webaiprovider::{
    Account, AsyncChatGPTWebAIProvider, ChatGPTModels, ChatGPTWebAIProvider,
    StreamEventKind, ToolKind,
};
use webaiprovider_browser_auth::prelude::*;

// Опционально: список профилей (`Account::list_profiles(Some("firefox"))`)
let _profiles = Account::list_profiles(None)?;

// Синхронный режим (вызывающий поток; None/None выбирает браузер и профиль по умолчанию):
let provider = ChatGPTWebAIProvider::from_browser(None, None)?;
// Или укажите браузер и профиль явно:
// let provider = ChatGPTWebAIProvider::from_browser(Some("firefox"), Some("default-release"))?;
provider.open()?;
let reply = provider
    .chats()
    .send("Привет!")
    .model(ChatGPTModels::GPT_6_2_AUTO)
    .tool(ToolKind::WebSearch)
    .collect()?;
println!("{}", reply.text);
provider.close()?;

// Асинхронный режим (реактор A2, независимый от рантайма: tokio, smol, async-std, tauri и др.):
let async_provider = AsyncChatGPTWebAIProvider::from_browser_async(None, None).await?;
async_provider.open().await?;
let mut stream = async_provider.chats().send("Привет!").stream();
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

// Опционально: список профилей (`await Account.listProfiles("firefox")`)
const _profiles = await Account.listProfiles();

// По умолчанию используется браузер и профиль ОС; для выбора передайте `{ browser, profile }`:
await using provider = await ChatGPTWebAIProvider.fromBrowser();
// await using provider = await ChatGPTWebAIProvider.fromBrowser({
//   browser: "firefox",
//   profile: "default-release",
// });

for await (const ev of provider.chats.stream("Привет!", { model: ChatGPTModels.GPT_6_2_AUTO })) {
  if (ev.kind === StreamEventKind.OutputDelta) process.stdout.write(ev.text);
}
```

---

## Архитектура

- **Общая основа C99 / C++20 (`libwebaiprovider`):**
  - Неблокирующий нативный **реактор A2** (`wp_reactor_*` поверх `libcurl` multi socket/timer), единый потоковый движок (`wp_operation_*` с повтором событий и backpressure `CURLPAUSE_RECV`), атомарное C99-хранилище (`wp_store_*`, `0o600` + `O_NOFOLLOW`), иерархический `CancelToken`, `Account` + `CookiePolicy` + SHA-256 `session_fingerprint` и жизненный цикл клиента (`Created` → `Opening` → `Open` → `Closing` → `Closed`).
  - Нативные движки C++20 для **ChatGPT** (SSE + C++ Sentinel VM + PoW/FNV-1a/XOR), **Claude** (SSE + определение организации), **Gemini** (UTF-16 JSPB + anti-XSSI) и **Grok** (NDJSON) с общими `BoundedCache` + `SingleFlight` каталогами моделей, `verify_account`, `chats` CRUD (`prepare`, `edit`, `retry`, `branch`, `move_to_project`, `download_resource`), вложениями, полным CRUD для `projects` (`list_chats`, `options`, `memory_share`, `attachments`), Deep Research (`start`, `approve`, `poll`, `cancel`) и движками распознавания речи (`audio_open_stream`, `transcribe`, `transcribe_stream`, `inspect`, `limits`).
  - Автономные потоковые `SseDecoder` и `JspbDecoder`, ограниченные `lz4_compress` / `lz4_decompress`, HTTP `parse_retry_after_ms`, извлекатели Markdown/источников/артефактов/файлов (`details.h`), привязанный к origin HTTP и WebSocket транспорт (`wp_transport_*`, `wp_ws_*` с RFC 6455 fallback), `SentinelRuntime`, а также подключаемые `wp_allocator_t` / `wp_transport_vtable_t`.
- **Опциональные модули `browser-auth`:**
  - Поиск профилей (`list_profiles`), извлечение cookies из `Local State` Chromium и снимков SQLite Firefox (`extract_cookies`, `extract_cookies_from_profile`), захват cookies через локальный CDP (`cdp_extract_cookies`) и интерактивный вход в браузере (`login_interactive`) в C, Python, Rust и Node.js.
- **Идиоматические SDK для языков (`C++20`, `Python`, `Rust`, `Node.js`):**
  - Тонкие строго типизированные фасады `WebAIProvider` / `AsyncWebAIProvider` с конкретными подклассами (`ChatGPTWebAIProvider`, `ClaudeWebAIProvider`, `GeminiWebAIProvider`, `GrokWebAIProvider`), статическими каталогами моделей (`ChatGPTModels`, `ClaudeModels`, `GeminiModels`, `GrokModels`, `Models`), единым `Audio` / `AsyncAudio` и `EventBus` (`flowevent` в Python; совместимый `EventBus` без внешних зависимостей в C++20, Rust и Node.js). Асинхронный ввод-вывод работает напрямую на реакторе среды (Python `asyncio`, Node.js `libuv`, общий C-реактор в Rust) без создания потоков на запрос.

Подробности см. в [Архитектуре нативного ядра][arch-docs] и [Событиях, транспорте и ошибках][events-docs].

---

## Безопасность и поведение

- Учетные данные браузера читаются строго локально и не передаются на сторонние серверы.
- Храните файлы cookies (`FileCredentialStore` записывает их атомарно с правами `0o600`) и токены вне логов и систем контроля версий.
- Загрузчики и транспорт проверяют публичные адреса назначения, закрепляют DNS и отклоняют редиректы (`3xx`).
- Ни `libwebaiprovider`, ни `webai-provider` не повторяют слепо `HTTP 429` (`RateLimited`) или `POST`-мутации; проверяйте `message_submitted == false` / `RequestNotSentError` перед повтором.

### Примечание о транспорте Gemini и защите от ботов

- **Коротко для пользователей:** Google усилил проверку защиты от ботов в новом веб-потоке Gemini. Поскольку WebAI Provider остаётся лёгкой библиотекой без встроенного скрытого браузера и не пытается обходить проверки антибота, он намеренно продолжает использовать устоявшийся прямой веб-транспорт Gemini. На практике временные/новые чаты обычно работают быстро, тогда как сохранённые (постоянные) чаты, продолжения, повторы и Deep Research могут отвечать медленнее, чем в браузере; при ротации cookies иногда возможна ошибка вроде `code=1097`, которая решается обновлением cookies или повторным входом.
- **Технические детали:**
  - Движок продолжает использовать протокол `StreamGenerate` / `batchexecute` без браузера с токенами `SNlM0e` / `f.sid`, догрузкой метаданных продолжения `r_...` / `rc_...` (`get_chat_async()` и fallback при промахе кэша в `send_stream_async()`), флагом `b[96] = 1` для новых постоянных/Deep Research ходов, `MaZiqc` (`/notebooks/view`) для списка чатов в блокнотах и батчингом WebChannel v8 S3 (`256 KiB` / `16` фреймов) для транскрипции аудио.
  - Новая браузерная аттестация (`BotGuard`/`WAA`) **намеренно не эмулируется и не обходится**; headless-браузер не встраивается, чтобы сохранить минимальный расход памяти и CPU.
  - Для потоковых HTTP-запросов применяется контроль низкой скорости (`CURLOPT_LOW_SPEED_LIMIT=1` + `CURLOPT_LOW_SPEED_TIME`) с верхним пределом `max(base_timeout * 3, 180s)` и таймаутом Deep Research `120s`, чтобы медленные постоянные ответы Gemini не обрывались на 60 с.

---

## Разработка и проверка

```bash
# Запуск всех тестовых наборов (C/C++, Python, Rust, Node.js)
./run_tests.sh

# Отдельные языковые наборы, ASan или живая матрица провайдеров
./tests/run_tests_c.sh
python bindings/python/tests/run_tests.py
./bindings/rust/tests/run_tests_rust.sh
./bindings/nodejs/tests/run_tests_node.sh
./run_live_tests.sh

# Линтер, форматирование, бенчмарки C99 и проверка сборки пакетов
ruff check . && ruff format --check .
./build/release/wp_benchmarks --quick
python -m build --sdist --wheel && twine check dist/*
```

Офлайн-бенчмарки и проверки инвариантов на чистом C99 описаны в [benchmarks/README.md][benchmarks-guide].

---

## Зависимости и лицензия

- **Нативное ядро (`libwebaiprovider`):** C99/C++20, `libcurl` (или `curl-impersonate`), OpenSSL/BoringSSL, `liblz4`, `yyjson` *(без зависимости от SQLite)*.
- **Десктопные модули `browser-auth` (`webaiprovider_browser_auth`):** `sqlite3` — используется **исключительно** опциональным десктопным аддоном для чтения локальных баз cookies Chromium/Firefox *(исключается при `WP_BUILD_ADDONS=OFF`)*.
- **Python (`webai-provider`):** C-расширение `webaiprovider._core` (`libwebaiprovider`), [flowevent][flowevent-repo] *(плюс опциональный `webaiprovider-browser-auth` -> `webai-provider[browser-auth]` для чтения cookies/CDP/входа в браузере)*.

Лицензия **GPL-3.0-only**. Подробности см. в [LICENSE][license] и [COPYRIGHT][copyright].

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
[readme-tr]: README-TR.md
[packages]: #пакеты-и-sdk
[install]: #установка-и-сборка
[quick-start]: #быстрый-старт
[architecture]: #архитектура
[security]: #безопасность-и-поведение
[development]: #разработка-и-проверка
[dependencies]: #зависимости-и-лицензия
[docs]: docs/en/README.md
[docs-tr]: docs/tr/README.md
[arch-docs]: docs/en/native-core.md
[events-docs]: docs/en/events-transport-and-errors.md
[tools-docs]: docs/en/tools-and-deep-research.md
[audio-docs]: docs/en/audio-and-transcription.md
[benchmarks-guide]: benchmarks/README.md
[repository]: https://github.com/TahsinCr/webai-provider
[changelog]: CHANGELOG.md
[releases]: https://github.com/TahsinCr/webai-provider/releases/latest
[license]: LICENSE
[copyright]: COPYRIGHT
[flowevent-repo]: https://github.com/TahsinCr/python-flowevent
