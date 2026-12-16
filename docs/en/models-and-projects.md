[← Previous: 02 · Chats, Responses, and Streaming](chats-and-streaming.md) · [Documentation Map](README.md) · [Next: 04 · Provider Guides →](provider-guides.md)

# 03 · Models, Effort Selection, and Projects

This guide explains how to discover models for an account, work with the 300-second catalog cache (`force_refresh`), select reasoning effort levels, and work with projects across **C**, **Python**, **Rust**, and **Node.js**.

---

## Contents

- [Model Discovery & Cache Refresh (`C` → `Python` → `Rust` → `Node.js`)](#model-discovery--cache-refresh-c--python--rust--nodejs)
  - [`MODEL_CATALOG_TTL = 300.0` Caching & SingleFlight Behavior](#model_catalog_ttl--3000-caching--singleflight-behavior)
- [Python High-Level Model & Effort Selection](#python-high-level-model--effort-selection)
  - [`Models` Tiers (`AUTO`, `LOW`, `MEDIUM`, `HIGH`) and `model.select()`](#models-tiers-auto-low-medium-high-and-modelselect)
  - [Static Catalogs (`ChatGPTModels`, `ClaudeModels`, `GeminiModels`, `GrokModels`)](#static-catalogs-chatgptmodels-claudemodels-geminimodels-grokmodels)
- [Projects, Workspaces, and Notebooks (`C` → `Python` → `Rust` → `Node.js`)](#projects-workspaces-and-notebooks-c--python--rust--nodejs)
- [Python Full Project CRUD, Instructions & Attachments](#python-full-project-crud-instructions--attachments)
  - [Creating, Updating, and Deleting Projects](#creating-updating-and-deleting-projects)
  - [`Project` Instructions and Project Chats](#project-instructions-and-project-chats)
  - [Project Attachments (`project.attachments`)](#project-attachments-projectattachments)

---

## Model Discovery & Cache Refresh (`C` → `Python` → `Rust` → `Node.js`)

The account's live model catalog is warmed when the client/provider session opens and cached in memory under single-flight coordination. Pass `force_refresh` (`1` / `True` / `true`) to bypass the cache and re-query the provider backend, then pass the chosen `model` (and optional `effort` where supported) when sending messages.

### 1. C (`C99 ABI`)

```c
wp_owned_str_t models_json = {0};
/* force_refresh = 0 reads cached catalog; 1 forces a network refresh */
if (wp_models_list(client, 0, &models_json, &err) == WP_OK) {
    printf("Models JSON: %.*s\n", (int)models_json.len, models_json.data);
    wp_owned_str_free(&models_json);
}

/* Pass model + effort on send: */
wp_chat_send_options_t send_opts;
wp_chat_send_options_init(&send_opts);
send_opts.prompt = WP_STR_LIT("Compare memory models in C and Rust.");
send_opts.model = WP_STR_LIT("gpt-5");
send_opts.effort = WP_STR_LIT("high");
```

### 2. Python (`webai-provider`)

```python
from webaiprovider import ChatGPTWebAIProvider, Models, WebAIAccount, WebAIProviderType

account = WebAIAccount.from_browser(WebAIProviderType.CHATGPT)
with ChatGPTWebAIProvider(account) as provider:
    # Read cached catalog (populated during open()), or call refresh() for live fetch:
    for model in provider.models.list():
        efforts = [e.id for e in model.efforts.list()]
        print(f"{model.id} ({model.name}) -> efforts={efforts}, default={model.default_effort_id}")

    fresh_models = provider.models.refresh()
    thinking = provider.models.find("thinking")
    selection = thinking if thinking else Models.AUTO

    chat = provider.chats.create("Analysis")
    print(chat.ask("Summarize the key differences.", model=selection).text)
```

### 3. Rust (`webai-provider`)

```rust
use webaiprovider::{AsyncChatSendOptions, ChatSendOptions, Client};

// Sync (`Client`):
let models_json = client.models().list(false)?; // true = force refresh
println!("Models payload: {models_json}");

let mut send_opts = ChatSendOptions::default();
send_opts.model = Some("gpt-5");
send_opts.effort = Some("high");

// Async (`AsyncClient`) — identical signature with `.await`:
// let models_json = async_client.models().list(false).await?;
// let async_opts = AsyncChatSendOptions::from(&send_opts);
```

### 4. Node.js (`webai-provider`)

```js
const modelsJson = await client.models.list(false); // true = force refresh
console.log("Models payload:", modelsJson);

for await (const ev of client.chats.stream("Compare models.", {
  model: "gpt-5",
  effort: "high",
})) {
  /* handle events */
}
```

### `MODEL_CATALOG_TTL = 300.0` Caching & SingleFlight Behavior

Across both the native C++20 core (`BoundedCache` + `SingleFlight`) and Python (`ModelsCollection` / `AsyncModelsCollection`), model catalogs use a **`300`-second (`MODEL_CATALOG_TTL = 300.0`)** in-memory cache lifetime:

- Within 300 seconds, catalog reads return immediately from the atomic snapshot (even an empty catalog is cached for the window).
- Concurrent callers arriving after expiration share **one single-flight refresh** rather than sending duplicate requests.
- Calling `force_refresh` (`provider.models.refresh()`, `models.list(true)`, `wp_models_list(client, 1, ...)`) or Python `authenticate()` / `forget_session()` invalidates the snapshot immediately.

[Back to top](#contents)

---

## Python High-Level Model & Effort Selection

### `Models` Tiers (`AUTO`, `LOW`, `MEDIUM`, `HIGH`) and `model.select()`

In Python, `provider.models` exposes `list()`, `get(model_id)`, `find(...)`, `search(...)`, `resolve(target)`, and `refresh()`. The `model=` parameter on `ask()`, `responses.create()`, `edit()`, and `retry()` accepts five forms (`Models` enum, `str`, `ModelRef`, `EffortRef`, or `ModelSelection`):

1. **Directly as `model=`:**
   - `Models.AUTO` — provider default model.
   - `Models.LOW` — lightest / fastest model in catalog order.
   - `Models.MEDIUM` — balanced mid-tier model.
   - `Models.HIGH` — highest-capability model in catalog order.
2. **Choosing reasoning effort (`model_ref.select(effort)`):**
   Calling `model_ref.select(Models.HIGH)` or `model_ref.select("extended")` produces a `ModelSelection(model, effort)`. Passing `effort=None` or `"auto"` keeps the default effort. Passing an `EffortRef` directly resolves both parent model and effort automatically via `SelectionResolver`. Ambiguous or unknown strings raise `AmbiguousMatchError` or `RemoteNotFound`. *(Note: `Grok` has no `EFFORT` capability; `efforts` is empty.)*

### Static Catalogs (`ChatGPTModels`, `ClaudeModels`, `GeminiModels`, `GrokModels`)

Static catalogs give IDE autocomplete on well-known identifiers and support `.list()`, `.get()`, `.find()`, `.search()`, `.contains()`, and `Catalog["id"]`:

```python
from webaiprovider import ChatGPTModels, GeminiModels, Models

sel1 = ChatGPTModels.get("gpt-6-thinking").select("extended")
sel2 = GeminiModels["gemini-neon"].select(Models.HIGH)
```

Because subscription tiers and server catalogs change over time, `provider.models.list()` / `refresh()` remains authoritative at runtime.

[Back to top](#contents)

---

## Projects, Workspaces, and Notebooks (`C` → `Python` → `Rust` → `Node.js`)

Projects (**ChatGPT Projects**, **Claude Projects**, **Gemini Notebooks**, and **Grok Workspaces**) group conversations around shared instructions and files. In **C**, **Rust**, and **Node.js**, the `v3.0.0` native C ABI exposes paginated project discovery; full project CRUD, instructions, and attachments are exposed in the **Python SDK** below.

### 1. C (`C99 ABI`)

```c
wp_owned_str_t projects_json = {0};
if (wp_projects_list_page(client, WP_STR_LIT(""), 20, &projects_json, &err) == WP_OK) {
    printf("Projects page JSON: %.*s\n", (int)projects_json.len, projects_json.data);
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
// Or async (`AsyncClient`):
// let projects_json = async_client.projects().list_page(None, 20).await?;
println!("Projects: {projects_json}");
```

### 4. Node.js (`webai-provider`)

```js
const projectsJson = await client.projects.listPage("", 20);
console.log("Projects:", projectsJson);
```

[Back to top](#contents)

---

## Python Full Project CRUD, Instructions & Attachments

### Creating, Updating, and Deleting Projects

- **`projects.create(title, *, instruction=None)`:** Creates a new project. *(ChatGPT also accepts `memory_share: bool = True`; pass `memory_share=False` to isolate project memory from global account memory.)*
- **`projects.update(project, *, title=None, instruction=None)`:** Updates only non-`None` fields under `project_lock` (reading current server state before patching); pass `instruction=""` to clear instructions.
- **`projects.delete(project)`:** Deletes the project remotely.
- Standard queries (`list`, `get`, `first`, `last`, `single`, `find`, `search`) work identically on `provider.projects`.

### `Project` Instructions and Project Chats

- `project.rename(title)` and `project.delete()`: Shorthand mutations on a project instance.
- `project.instruction`: `.get() -> str`, `.edit(text: str) -> str`, `.clear() -> None` (`edit("")`).
- `project.chats`: A full `RemoteCollection` scoped to chats living inside that project.

```python
with ClaudeWebAIProvider(account) as provider:
    project = provider.projects.create("Backend", instruction="Use Python 3.10+ type hints.")
    chat = provider.chats.create("Split module", project=project)
    chat.ask("Split auth.py into focused helpers.")

    for c in project.chats.list(limit=10):
        print(c.title, c.remote_id)
```

### Project Attachments (`project.attachments`)

Attach local files or inline text resources directly to a project:

| Method | Primary Input | Role |
| --- | --- | --- |
| `create` | `file_or_data`, `resource_type=None` | Attaches a file, text, or `Attachment` |
| `create_many` | `*items` | Batch-attaches multiple items |
| `list` / `get` | standard query arguments | Fetches current project attachments |
| `download` | `attachment` | Downloads remote or reads local draft |
| `delete` / `delete_many` | `attachment` / `*attachments` | Removes remote attachments |
| `update` | `attachment`, `**options` | Updates unsent local drafts |

- **`create(file_or_data, resource_type=None, *, name=None, mime_type=None, **options)`:** Accepts a `Path`/file path (`resource_type="file"`), string (`resource_type="text"`), or `Attachment`; raw `bytes` are rejected with `UnsupportedOperationError`.
- **`create_many(*items)`:** Attaches multiple items (max 2 concurrent uploads on ChatGPT; rolls back partial uploads on failure).
- **`download(attachment)`:** Downloads remote resources with SSRF pinning or reads bytes directly from an unsent local draft.
- **`update(attachment, **options)`:** Operates strictly on unsent local project drafts.

```python
from webaiprovider import Attachment, GeminiWebAIProvider, WebAIAccount, WebAIProviderType

account = WebAIAccount.from_browser(WebAIProviderType.GEMINI)
with GeminiWebAIProvider(account) as provider:
    nb = provider.projects.create("Research")
    r1 = nb.attachments.create(
        "Benchmark result: native C99 core active.", "text", name="result.txt"
    )
    r2 = nb.attachments.create(Attachment.from_path("report.pdf"))

    print("Sources:", [a.name for a in nb.attachments.list()])
    nb.attachments.delete_many(r1, r2)
    nb.delete()
```

### Native Multi-Language Parity (`C` → `Rust` → `Node.js`)

Project CRUD, project options, listing chats inside a project, and project attachments are also native across C, Rust, and Node.js:

- **C (`C99 ABI`):** `wp_projects_{list_page,list_chats,options,get,create,update,delete}` and `wp_projects_attachments_{list,upload,delete}`
- **Rust (`webai-provider`):** `projects().{list_projects,list_chats,options,get,create,update,delete,list_attachments,upload_attachment,delete_attachment}` (both sync `Client` and `AsyncClient`)
- **Node.js (`webai-provider`):** `provider.projects.{list,listChats,options,get,create,update,delete,listAttachments,uploadAttachment,deleteAttachment}` and `project.listChats()` / `project.attachments.*`

[Back to top](#contents)

---

[← Previous: 02 · Chats, Responses, and Streaming](chats-and-streaming.md) · **Next:** [04 · Provider Guides →](provider-guides.md)
