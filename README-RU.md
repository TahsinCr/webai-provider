[![CI][ci-shield]][ci-url]
[![PyPI][pypi-shield]][pypi-url]
[![C99 ABI / C++20][native-shield]][arch-docs]
[![Python 3.10+][python-shield]][python-url]
[![GPL-3.0-only][license-shield]][license]
[![Sponsor][sponsor-shield]][sponsor-url]

[English][readme-en] | [Türkçe][readme-tr] | **Русский**

# WebAI Provider (`v3.0.0`)

[Репозиторий][repository] · [История изменений][changelog] · [Последний релиз][releases] · [Архитектура нативного ядра][arch-docs] · [Лицензия GPL-3.0][license]

Мультиязычные клиенты для веб-сессий **ChatGPT**, **Claude**, **Gemini** и **Grok**, построенные на общем **нативном ядре C++20 с чистым C99 ABI (`libwebaiprovider`)**, с официальными SDK для **C/C++20**, **Python** (`webai-provider`, async и blocking), **Rust** (`webaiprovider`) и **Node.js** (`webaiprovider`, N-API v8 + TypeScript), а также опциональными модулями **`browser-auth`** для локального чтения cookies и CDP-захвата на десктопе.

> **[Документация на английском][docs]** · **[Документация на турецком][docs-tr]** — установка и сборка, потоковая передача чата, управление моделями и проектами, [инструменты и Deep Research][tools-docs], [распознавание речи][audio-docs] и справочник API с примерами в порядке **C → Python → Rust → Node.js**.

> **Примечание:** Доступные модели, функции и лимиты использования зависят от вашей веб-подписки и уровня аккаунта у провайдера. Веб-сайты и закрытые протоколы провайдеров могут меняться без предупреждения. Проект независимый и не связан с OpenAI, Anthropic, Google или xAI.

---

## Установка и сборка

Все четыре языка опираются на единое ядро `libwebaiprovider` (`v3.0.0`). Десктопные аддоны **browser-auth** вынесены отдельно, поэтому мобильные и серверные сборки (`WP_BUILD_ADDONS=OFF`) не зависят от SQLite и браузеров.

### 1. C (`C99 ABI` / `C++20` через CMake)

```bash
cmake --preset release
cmake --build --preset release
# Для Android/iOS или серверов без SQLite и десктопных аддонов:
cmake -B build/mobile -DWP_BUILD_ADDONS=OFF -DWP_BUILD_BENCHMARKS=OFF -DWP_BUILD_TESTS=OFF
```

### 2. Python (`webai-provider` — Python 3.10+)

```bash
pip install webai-provider
# Опциональный нативный модуль для профилей браузера и чтения cookies:
pip install -e ./bindings/python/browser-auth
```

### 3. Rust (`webaiprovider`)

Единый crate, включающий эргономичные безопасные обёртки и низкоуровневый FFI `webaiprovider::sys`, плюс опциональный `webaiprovider-browser-auth`:

```toml
[dependencies]
webaiprovider = { path = "bindings/rust/webaiprovider" }
webaiprovider-browser-auth = { path = "bindings/rust/browser-auth" }
```

### 4. Node.js (`webaiprovider` — Node 18+)

Чистый C99 Node-API (`napi_async_work` + `napi_threadsafe_function`), типы TypeScript и опциональный пакет `@webaiprovider/browser-auth`:

```bash
npm run build
npm --prefix bindings/nodejs/browser-auth run build
```

---

## Быстрый старт (`C` → `Python` → `Rust` → `Node.js`)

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
    return 0; /* 0 = продолжить; ненулевое значение = отмена (WP_ERR_CANCELLED) */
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
    send_opts.prompt = WP_STR_LIT("Здравствуйте!");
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

### 2. Python (`AsyncWebAIProvider` и `WebAIProvider`)

```python
import asyncio
from webaiprovider import AsyncChatGPTWebAIProvider, OutputDelta, WebAIAccount, WebAIProviderType


async def main() -> None:
    account = WebAIAccount.from_browser(WebAIProviderType.CHATGPT, browser="firefox")

    async with AsyncChatGPTWebAIProvider(account) as provider:
        models = await provider.models.list()
        chat = await provider.chats.create("Быстрый старт")
        operation = chat.responses.create("Здравствуйте!", model=models[0])

        async for event in operation.stream():
            if isinstance(event, OutputDelta):
                print(event.delta, end="", flush=True)


asyncio.run(main())
```

Для блокирующего кода используйте `ChatGPTWebAIProvider(account)` — вызовы выполняются напрямую в вызывающем потоке без фонового цикла событий. Если расшифровка cookies с диска заблокирована (например, Windows v20 App-Bound Encryption), используйте `WebAIAccount.from_login(provider)` или CDP-захват через `browser-auth`.

### 3. Rust (`webaiprovider`)

```rust
use webaiprovider::{
    Account, AsyncChatSendOptions, AsyncClient, ChatSendOptions, Client, ProviderType, Runtime,
    StreamEventKind,
};

// Блокирующий режим (ноль зависимостей, вызывающий поток):
let rt = Runtime::new()?;
let account = Account::from_cookies(&rt, ProviderType::ChatGPT, &[("__Secure-next-auth.session-token", "<token>")])?;
let mut client = Client::create(&rt, &account)?;
client.open()?;

client.chats().send_stream("Здравствуйте!", &ChatSendOptions::default(), |ev| {
    if ev.kind == StreamEventKind::OutputDelta { print!("{}", ev.text); }
    true
})?;
client.close()?;

// Асинхронный режим (не зависит от runtime: работает с tokio, smol, async-std, tauri и др.):
let async_client = AsyncClient::create(&rt, &account)?;
async_client.open().await?;
let mut stream = async_client.chats().stream("Здравствуйте!", &AsyncChatSendOptions::default());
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
for await (const ev of client.chats.stream("Здравствуйте!")) {
  if (ev.kind === StreamEventKind.OutputDelta) process.stdout.write(ev.text);
}
await client.close();
```

---

## Архитектура и ключевые возможности

- **Общая основа C99 / C++20 (`libwebaiprovider`):**
  - Нативный `Runtime` (общий пул соединений/DNS/cookies `CURLSH*`), иерархический `CancelToken` (мгновенная отмена через `curl_multi_wakeup()`), `Account` + `CookiePolicy` + SHA-256 `session_fingerprint` и жизненный цикл `Client` с привязкой к origin.
  - Нативные движки C++20 для **ChatGPT** (SSE + C99 Sentinel PoW/FNV-1a/XOR), **Claude** (SSE + выбор организации), **Gemini** (UTF-16 JSPB + anti-XSSI-префикс) и **Grok** (NDJSON), общий каталог моделей (`300 с` TTL + `SingleFlight`), пагинация/CRUD/ветвление чатов, `projects.list_page`, `audio.limits` и `research.cancel`.
  - Независимые от HTTP инкрементальные декодеры `SseDecoder` и `JspbDecoder`, ограниченный `lz4_compress` / `lz4_decompress`, парсер `parse_retry_after_ms`, HTTP/WebSocket-транспорт (`wp_transport_*`, `wp_ws_*`), а также кастомный аллокатор `wp_allocator_t` и `wp_transport_vtable_t`.
- **Опциональные модули `browser-auth`:**
  - Поиск профилей (`list_profiles`), чтение SQLite/хранилищ браузера (`extract_cookies`, `extract_cookies_from_profile`) и извлечение cookies через локальный CDP WebSocket (`cdp_extract_cookies`) доступны в C, Python, Rust и Node.js.
- **Высокоуровневый Python SDK (`webai-provider`):**
  - Согласованные асинхронный (`AsyncWebAIProvider`) и блокирующий (`WebAIProvider`) API, прозрачно ускоряемые через `webaiprovider._core`: `Chat` / `Message` / `Response` / `ResponseParts` (`ThinkingPart`, `ToolPart`, `TextPart`), `MessageOperation` (`wait_for()`, `OperationHooks`), `chat.move_to()`, `get_with_responses()`, полный CRUD по проектам и вложениям, шина событий на базе `flowevent`, инструменты (`WebSearchTool`, `ImageGenerationTool`, `DeepResearchTool` с `start_research()`, `wait_research()` и `Artifact`), а также распознавание речи `provider.audio` для всех четырёх провайдеров ([Документация по аудио][audio-docs]).

---

## Низкоуровневый транспорт и декодеры кадров

Все привязки поддерживают конфигурацию транспорта (`verify_tls`, `allow_private_ips`, тайм-ауты, прокси) и потоковые декодеры (`SseDecoder` / `SSEFrameDecoder`, `JspbDecoder` / `JSPBFrameDecoder`). В Python `provider.transport` (`HTTPTransport`, `HttpSession`, `TransportConfig`) обеспечивает проверку путей, закрепление DNS, запрет перенаправлений и изоляцию лимитов на аккаунт; в C заголовок `include/webaiprovider/transport.h` дополнительно открывает `wp_transport_*`, `wp_ws_*` и `wp_transport_vtable_t`.

Подробности приведены в [05 · События, транспорт и ошибки][events-docs].

---

## Безопасность и поведение

- Cookies браузера считываются локально; библиотека не отправляет учетные данные на сторонние серверы SiopeChat.
- Храните файлы cookies (`FileCredentialStore` атомарно создаёт их с правами `0o600`) вне журналов и систем контроля версий.
- Загрузчики проверяют публичные адреса, закрепляют IP после DNS и блокируют перенаправления (`3xx`).
- Ошибки `HTTP 429` (`RateLimited`) и мутации `POST` не повторяются автоматически; перед повторной попыткой проверяйте `message_submitted == false` / `RequestNotSentError`.

---

## Разработка и проверка

```bash
# Нативная сборка C99 / C++20, тесты и офлайн-бенчмарки на C99
cmake --preset release && cmake --build --preset release
ctest --preset release --output-on-failure
./build/release/wp_benchmarks --quick

# Проверка Python: линтер, форматирование, тесты и пакеты
ruff check .
ruff format --check .
python run_tests.py
python -m build --sdist --wheel && twine check dist/*

# Тесты Rust и Node.js
cargo test
npm test && npm --prefix bindings/nodejs/browser-auth test
```

Офлайн-бенчмарки и проверки инвариантов на чистом C99 описаны в [benchmarks/README.md][benchmarks-guide].

---

## Зависимости и лицензия

- **Нативное ядро (`libwebaiprovider`):** C99/C++20, `libcurl` (curl-impersonate), OpenSSL/BoringSSL, `liblz4`, `yyjson`, `sqlite3` *(только при включении десктопного модуля `browser_auth`)*.
- **Python (`webai-provider`):** `curl-cffi`, `orjson`, `lz4`, `browser-cookie3`, [flowevent][flowevent-repo], [flowpipeline][flowpipeline-repo], [flowcoord][flowcoord-repo].

Лицензия **GPL-3.0-only**. Подробности см. в [LICENSE][license] и [COPYRIGHT][copyright].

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
[readme-tr]: README-TR.md
[docs]: docs/en/README.md
[docs-tr]: docs/tr/README.md
[arch-docs]: docs/architecture/native-core.md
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
[flowpipeline-repo]: https://github.com/TahsinCr/python-flowpipeline
[flowcoord-repo]: https://github.com/TahsinCr/python-flowcoord
