# Changelog

The format follows [Keep a Changelog 1.1.0](https://keepachangelog.com/en/1.1.0/).

## [Unreleased]

## [3.3.8] - 2027-01-02

### Fixed

- Reject stale ChatGPT `/api/auth/session` HTTP 200 responses that include an `"error"` field (such as `"RefreshAccessTokenError"`) or an already-expired JWT `exp` claim in both `ChatGPTProviderEngine::open_async` and `verify_account_async` (`src/providers/chatgpt_provider.cpp`), returning `WP_ERR_ACCOUNT_PAUSED` immediately instead of silently proceeding with an expired token that fails every `/backend-api/*` call with HTTP 401; added regression tests in `tests/test_providers.cpp`.
- Iterate across detected browser profiles in `wp_browser_extract_cookies` (`src/browser_auth.cpp`) when no explicit `profile_id` is given, preferring the first profile whose extracted cookies satisfy the provider cookie policy instead of stopping at the first empty profile.
- Build modern OpenSSL 3.5 + nghttp2 1.65 + libcurl 8.13 (with HTTP/2 and native WebSockets) in `tools/build_manylinux_curl.sh` for `manylinux_2_28` Linux wheel builds instead of AlmaLinux 8's 2018 `libcurl 7.61.1` / `OpenSSL 1.1.1k`, preventing Cloudflare TLS fingerprint 403 rejections and enabling `curl_ws_*` on Linux wheels.
- Auto-reconfigure `build/release` via `cmake --preset release` in `run_live_tests.sh` when `WP_BUILD_SHARED` or `WP_BUILD_LIVE_TOOLS` was previously cached as `OFF`.

## [3.3.7] - 2027-01-02

### Changed

- Advance the product and package versions to 3.3.7 while retaining core ABI 3.0.0 and all existing native exports. Derive the core SONAME major from the public header, check the loaded ABI in SDK entry points, and verify Linux x86-64 exports and record layouts in CI.
- Accept larger runtime, operation, SSE and JSPB option records with a complete ABI 3 prefix. Existing field offsets, array strides and by-value signatures are unchanged.
- Use binary search to locate the next replay event for polling and waiting. In a local synthetic benchmark with 10,000 retained events, 2,000 polls took 9.62 ms median versus 88.81 ms before the change.

### Fixed

- Skip notification subscriptions removed during dispatch and drain active callbacks before reclaiming their userdata. Keep Python callables alive across reentrant unsubscribe and release them on close.
- Avoid resetting or writing an error record whose declared nonzero size is smaller than the ABI 3 record.
- Derive the local Node.js packer's expected native ABI from the C header rather than a stale ABI 2 constant; align release metadata, documentation and local dependency lock.

## [3.3.6] - 2027-01-01

### Fixed

- Force HTTP/1.1 (`CURLOPT_HTTP_VERSION = CURL_HTTP_VERSION_1_1`) and a fresh connection (`CURLOPT_FRESH_CONNECT = 1L`) for WebSocket handles in `src/transport/curl_websocket.cpp`, fixing a `SIGSEGV` crash inside `http2_send` when older `libcurl` builds with `nghttp2` and without native WebSocket support (e.g. `manylinux_2_28` `libcurl 7.61.1`) negotiate ALPN `h2` or reuse pooled HTTP/2 sockets on `CURLOPT_CONNECT_ONLY = 1L` handles; also include the HTTP status code on handshake errors.
- Require a non-empty `accessToken` and refresh `access_token_` in `ChatGPTProviderEngine::verify_account_async` (`src/providers/chatgpt_provider.cpp`) so expired `/api/auth/session` `{}` responses are properly reported as `WP_ERR_ACCOUNT_PAUSED`.
- Deduplicate progressive cumulative `TranscriptText` revisions within an active utterance in `ClaudeSpeechSession` and identical `is_final` + `speech_final` utterances in `GrokSpeechSession` (`src/audio/speech_engines.cpp`) with UTF-8 Unicode case-folding (Latin, Turkish `İ/ı`, Cyrillic, Greek) and unit tests in `tests/test_audio.cpp`, and remove an unused `utterance_active_` member from `GeminiSpeechSession`.

## [3.3.5] - 2027-01-01

### Added

- Added blocking condition-variable-backed `wp_operation_wait_events()` (`include/webaiprovider/operation.h`, `src/operation.cpp`) and Rust `Operation::wait_events()` (`bindings/rust/webaiprovider/operation.rs`) with timeout and isolated waiter cancel-token support so streaming consumers wake immediately instead of polling with `sleep`.

## [3.3.4] - 2026-12-31

### Fixed

- Flatten nested `gizmo.memory_scope` and `gizmo.gizmo.memory_scope` fields to top-level `memory_scope` in `normalize_page_json(..., is_projects=true)` (`src/providers/common.cpp`), so project-list responses preserve `project_only` / `global` memory scope consistently across all bindings.
- Update the ChatGPT `snorlax/sidebar` mock in `tests/test_providers.cpp` to verify nested `gizmo.gizmo.memory_scope` flattening.

## [3.3.3] - 2026-12-30

### Fixed

- Preserved `message_submitted` (`WP_TRISTATE_FALSE` / `WP_TRISTATE_UNKNOWN`) across `check_http_status` (`400`, `401`, `403`, `404`, `405`, `413`, `422`, `429`, `501` → `WP_TRISTATE_FALSE`; `302`, `500`, `503` → `WP_TRISTATE_UNKNOWN`) and propagated `st.policy_message_submitted` through both policy-abort branches in `curl_transport.cpp` (consolidating the duplicated `set_error` call).
- Updated `GrokProviderEngine::verify_account_async` to call `POST /rest/modes` (`{"locale":"en"}`) instead of the removed `GET /rest/app-chat/models` endpoint (404), and shared the `kLocaleBody` constant between `list_models_async` and `verify_account_async`.
- Unwrapped Grok `/rest/workspaces/{id}/files/upload` responses from `{"file": {...}}` in `upload_project_attachment_async` so all language bindings receive consistent flat attachment JSON (`id`/`assetId`, `name`, `mimeType`).
- Capped ChatGPT `list_chats_async` and `list_project_chats_async` page limits at `50` to avoid live `HTTP 422` rejections when callers request `limit=100`.
- Added offline regression tests covering HTTP `message_submitted` tristate classification (`tests/test_transport.cpp`), Grok `verify_account()`, Grok `upload_attachment` unwrapping, and ChatGPT `list_chats` limit clamping (`tests/test_providers.cpp`).

## [3.3.2] - 2026-12-27

### Fixed

- Fixed `wp_browser_login_interactive` hanging after login when a provider uses chunked session cookies (such as ChatGPT's `__Secure-next-auth.session-token.0`/`.1` or Claude's chunked `sessionKey`) or alternative cookie names (`__Secure-authjs.session-token`, Grok's `sso-rw`) by validating polled cookies against `wp_cookie_policy_validate` instead of exact single-cookie matching.
- Added a brief post-login cookie settle re-poll in `wp_browser_login_interactive` so companion cookies (`cf_clearance`, `oai-did`, `lastActiveOrg`, `sso-rw`, Gemini `__Secure-1PSIDTS`/`OSID`) land before gracefully closing the temporary browser via CDP `Browser.close`.
- Hardened interactive CDP login across Windows/macOS/Linux: added `--remote-allow-origins=*`, increased per-poll CDP timeout to 2000ms, preferred `type == "page"` targets in `/json/list` fallback, and added automatic `Network.getAllCookies` fallback when `Storage.getCookies` returns a CDP error.
- Enabled `webaiprovider_browser_auth` addon build and CDP/chunked-cookie unit tests on Windows CI runners.

## [3.3.1] - 2026-12-27

### Fixed

- Fixed Windows Chromium executable discovery in `browser_auth.cpp` (`WP_BROWSER_BIN`, `ProgramFiles`, `ProgramFiles(x86)`, `ProgramW6432`, `LOCALAPPDATA`, Registry `App Paths` across 64/32-bit `HKCU`/`HKLM`, and `PATH`) covering Chrome, Edge (including `Program Files (x86)`), Brave, Brave Origin, Chromium, Vivaldi, and Opera while respecting the requested browser selector.
- Fixed Windows cookie database snapshotting by reading via `CreateFileW` with `FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE` and returning explicit lock guidance (`used by another process`) when Chromium holds an exclusive lock on `Cookies`.
- Fixed Windows UTF-8/UTF-16 path handling (`_wgetenv`, `MultiByteToWideChar`/`WideCharToMultiByte`, UTF-8 paths passed to `sqlite3_open_v2`, `CreateProcessW` for interactive login) and replaced hardcoded CDP port `9222` with Winsock dynamic loopback port allocation.
- Linked `advapi32` (and `ws2_32` in CMake browser-auth targets) on Windows in `CMakeLists.txt` and `bindings/rust/browser-auth/build.rs`.

## [3.3.0] - 2026-12-24

### Added

- Expanded C99 ABI (`3.0.0` / `0x30000`, `libwebaiprovider.so.3`) with `uint32_t struct_size` on `wp_audio_config_t` and `wp_transcription_event_t` (single clean struct layout without duplicate `v2` types), `wp_audio_config_init`, `wp_audio_limits_for_provider`, `wp_audio_validate_for_provider`, and `wp_audio_validate` (`include/webaiprovider/{abi,types,webaiprovider}.h`, `src/client.cpp`).
- Added `WP_CAP_TEMPORARY_MULTI_TURN` (`23` / `temporary_multi_turn`, `Capability::TemporaryMultiTurn` / `Capability.TemporaryMultiTurn`), enabled for all 4 providers (ChatGPT, Claude, Gemini, and Grok).
- Added live-discovered Claude models to the static `ClaudeModels` catalog across C++20, Python, Rust, and Node.js/TypeScript (`16` total): `SONNET_5_6` (`claude-sonnet-5-6`, default `medium`), `OPUS_4_5` (`claude-opus-4-5-20251101`, default `high:extended`), and `OPUS_4_1` (`claude-opus-4-1-20250805-claude-ai`).
- Added distinct streaming lifecycle event kinds: `WP_TRANSCRIBE_SERVER_STOP_REQUESTED` (`9`), `WP_TRANSCRIBE_SESSION_EXPIRED` (`10`), and `WP_TRANSCRIBE_DISCONNECTED` (`11`), plus `timeout_ms` on `wp_audio_config_t` and `revision`, `audio_start_ms`, `audio_duration_ms`, and `session_expires_at_ms` on `wp_transcription_event_t` (`src/audio/speech_engines.cpp`).
- Structured `provider_audio_limits_json` with separate `file` and `stream` limit objects, `max_buffer_bytes`, `session_ttl_ms`, `supported_sample_rates`, `supported_channels`, `supported_languages` (`null` when unpublished), `supports_auto_language`, `supports_partial_transcript`, `supports_final_transcript`, `supports_audio_context_prompt`, `max_concurrent_sessions`, and `limit_kinds` (`"known" | "unknown" | "unlimited"`).
- Exposed typed `AudioLimits` (including `AudioFileLimits`, `AudioStreamLimits`, `LimitKind`), `Audio::validate` / `AsyncAudio::validate`, `audio_limits_for_provider`, `validate_audio_for_provider`, `timeout_ms`, and new `TranscriptionEvent` fields across C++20 (`webaiprovider.hpp`), Rust, Python, and Node.js/TypeScript.
- Added a zero-overhead, sanitized VCR tap recorder (`src/transport/tap_recorder.{hpp,cpp}`) wired into `curl_transport` and `curl_websocket` with thread-local scoping (`TapRecorderScope`) and scenario tagging (`TapScenarioScope`) to capture HTTP, streaming SSE, and WebSocket sessions without persisting secrets.
- Replaced the legacy Python live test suite with a two-stage native C++20 live & 4-language replay parity suite under `tools/live_tests/` and `run_live_tests.sh`:
  - Stage 1 (`wp_live_tests`): Runs all 4 providers (`chatgpt`, `claude`, `gemini`, `grok`) in parallel with pacing gates, cleanup journal recovery (`./data/live/cleanup-*.json`), atomic tape staging (`.tmp` → `rename`), low/standard thinking effort selection, `send.temporary_multi_turn`, `tool.image_gen`, `tool.deep_research` plan + cancel (full run opt-in via `--deep-research`), `--all-models`, transient GET timeout retry, Auto router skipping, and 429 fast-bail.
  - Stage 2 (`wp_replay_server` + C, Python, Rust, and Node.js parity runners): Replays recorded sanitized tapes plus synthetic fault-injection routes (`404`, `501`, ChatGPT attachment 404 fallback, and Gemini `batchexecute` POST-body faults) across all 4 bindings with zero remote requests, covering `audio.inspect`, `audio.validate`, and `messages.send_stream` (`11–12` checks per provider).
- Added offline regression tests covering Claude `content[].text` retry resolution, `HTTP 501` mapping, sized audio configs, `wp_audio_validate`, `revision`, `session_expires_at_ms`, `server.stop_requested`, Grok timestamps/detected language, and unexpected `DISCONNECTED` events (`tests/test_providers.cpp`, `tests/test_transport.cpp`, `tests/test_audio.cpp`, `bindings/rust/tests/offline.rs`, `bindings/nodejs/tests/webaiprovider.test.mjs`).
- Verified ChatGPT live audio limits via one-off real-speech probes (16 kHz mono PCM16, `sample_en.wav`, 2026-12-22; temporary probe removed from `wp_live_tests`):
  - **Buffer (`4.50 MiB` burst / `147.46s`):** `push` accepted all bytes (`230` partials), `finish` failed at `29.18s` with `WP_ERR_TRANSCRIPTION` (`302`: `"Streaming ASR failed before producing a final transcript."`, no `server_stop_requested` / `session_expired` / `disconnected`).
  - **Utterance (`35.00s` real-time paced / `1.07 MiB`):** Succeeded (`push_rc=0`, `fin_rc=0`, `75` partials, `1` final / `809` chars) — `30s` is client config guidance rather than a hard server cutoff.
  - **Session TTL (`308.12s` idle):** Server advertised `session.expires_at_ms` at `+299.85s` (`~300s`); no proactive expiry event fired while idle, and `finish` after expiry failed with `WP_ERR_TRANSCRIPTION` (`302`: `"Dictation session ... was not found."`).

### Changed

- Bumped package versions to `3.3.0` and C99 ABI major version to `3.0.0` (`0x30000`, `libwebaiprovider.so.3`; `libwebaiprovider_browser_auth.so.2` unchanged). Existing native C binaries linked against `libwebaiprovider.so.2` must be recompiled against the `3.0.0` headers and initialize `wp_audio_config_t` via `wp_audio_config_init()` (no duplicate `v2` structs; Python, Rust, and Node.js SDK consumers pick this up through their rebuilt packages).
- Updated `tools/live_tests/README.md`, `tools/live_tests/parity/scenarios_spec.md`, `CMakeLists.txt`, and `.gitignore` for the native C++20 `wp_live_tests` / `wp_replay_server` / `wp_api_parity_c` targets and ignored local `./data/recordings/` tapes.
- Updated `run_live_tests.sh` to support `--stage live|replay|all`, `--provider`, `--binding`, `--scenario`, `--account`, `--browser`, `--all-models`, `--deep-research`, `--no-record`, `--no-faults`, `--recover`, `--clean-recordings`, and `--with-offline`.

### Removed

- Removed the legacy Python live test suite (`tools/run_live_tests.py` and `tools/live_tests/{test_*.py,support/*.py}`) in favor of the unified native C++20 Stage 1 runner and 4-language Stage 2 VCR replay matrix.

### Fixed

- Fell back to ChatGPT project metadata when `GET /backend-api/gizmos/<id>/files` returns `HTTP 404` in `src/providers/chatgpt_provider.cpp`.
- Resolved Claude `WP_ACTION_RETRY` prompts from `chat_messages[].content[].text` when top-level `text` is empty (`src/providers/claude_provider.cpp`), fixing `HTTP 400` retry errors under `rendering_mode=messages`.
- Mapped `HTTP 501 Not Implemented` responses to `WP_ERR_UNSUPPORTED_OPERATION` in `src/transport/network_policy.cpp` (e.g., Grok `chats.rename` and `projects.list_chats`).
- Exposed `default_thinking_effort: "standard"` on Gemini models when `implicit_code` is absent, added `low`/`dusuk` → `standard` and `high`/`yuksek` → `extended` effort aliases, set `b[96] = 1` for new persistent/deep-research turns, and raised deep-research `tool_timeout_ms` to `120000` (`src/providers/gemini_provider.cpp`).
- Switched streaming transfers in `src/transport/curl_transport.cpp` to `CURLOPT_LOW_SPEED_LIMIT=1` + `CURLOPT_LOW_SPEED_TIME` with a `max(base_timeout * 3, 180000)` hard cap (preventing premature 60s aborts on slow Gemini persistent/deep-research streams) and added `CURLOPT_DNS_CACHE_TIMEOUT=300L`.
- Referenced the Node.js libuv `wakeup_async` handle via `uv_reactor_op_begin` / `uv_reactor_op_end` during both active async client calls and `js_client_send_stream` (`bindings/nodejs/webaiprovider/wp_napi.c`), preventing standalone Node.js scripts from exiting before `open()` or `chats.stream()` settles.
- Fixed VCR replay matching (`tools/live_tests/replay_server/matcher.cpp`, `http_ws_server.cpp`): added UUID path-segment normalization (`{uuid}`) for Claude completions, reversed Step 3/4 fallback iteration to reuse the latest matching tape entry, preferred Gemini `GET /app` entries containing `SNlM0e` over transient bootstrap responses, and stubbed `/backend-api/sentinel/chat-requirements/{prepare,finalize}` during fault-mode replay.
- Initialized `wp_audio_config_t` via `wp_audio_config_init()` across `audio.transcribe`, `audio.transcribe_stream`, `audio.session`, and `audio.session_cancel`, checked `wp_audio_stream_push()` return codes before finishing/cancelling, and removed the temporary `--probe-audio-limits` flag from `wp_live_tests` / `run_live_tests.sh`.
- Made `CredentialStore` (`tools/live_tests/common/credentials.{hpp,cpp}`) thread-safe with mutex-guarded atomic JSON updates, auto-refreshed `default-browser` cookies across all 4 providers outside the lock so parallel runs never block or stall on rotated sessions (honoring `--browser` and skipping disk writes when unchanged), and added a one-shot refresh retry in `tools/live_tests/c_live_runner/scenarios.cpp` if `client.open` or `models.list` hits `WP_ERR_AUTH` / `WP_ERR_ACCOUNT_PAUSED`.
- Fixed Stage 2 parity runners (`python_parity.py`, `node_parity.mjs`, `rust_parity/src/main.rs`) for `audio.inspect` and `messages.send_stream` (`WP_AUDIO_WAV=2`, `return True` stream callback, `provider.audio.inspect`, `provider._client.chats.stream`, and Rust `create_operation` + `poll_events`).
- Hydrated missing Gemini continuation metadata (`r_...` / `rc_...`) in `get_chat_async()` and on cold cache miss in `send_stream_async()`, plus legacy `rc_...` candidate ID fallback when matching `WP_ACTION_RETRY` / `WP_ACTION_EDIT` turns (`src/providers/gemini_provider.cpp`, covered by offline regression tests in `tests/test_providers.cpp`).
- Returned full v3.3.0 structured `provider_audio_limits_json(...)` from all 4 providers' `audio_limits()` methods (removing stale 5-field stubs), fixed `WP_AUDIO_UNKNOWN`/compressed-format handling in `transcribe_audio_bytes_async`, preserved Grok `chunk_` text on `speech_final`, added `encoding=opus` for Claude STT, guarded `WP_BUILD_LIVE_TOOLS` with `EXISTS` for sdist/crate packaging, removed erroneous `WP_STATIC=1` from `webaiprovider_browser_auth_obj` (restoring all 11 `wp_browser_*` shared exports), fixed ChatGPT warm-cache model list & pagination cursor synthesis, forwarded Grok `list_project_chats_async` cursor, filtered Deep Research output events, added `cancel` checks in `wp_research_*`, guarded Gemini `ot_err.message` null deref / `wp_error_reset(&herr)` / loopback-only mock fallback, aligned Rust capability traits + `nextCursor`, passed Python `transcribe(timeout=...)`, aligned Windows vcpkg cache keys (`vcpkg-win-x64-v2` with `sqlite3`), deleted 3 unused concurrency headers (`keyed_limiter.hpp`, `latest_coordinator.hpp`, `pipeline.hpp`) and dead Python/C++ helpers, updated `bindings/nodejs/tests/tsconfig.json` to `module: "ESNext"` + `moduleResolution: "bundler"` for TypeScript 6/7 compatibility, and updated stale `v3.2.7` / `stream_bounded` / C audio docs.
- Implemented `GeminiProviderEngine::list_project_chats_async` using `batchexecute` RPC `MaZiqc` (`[limit, cursor, [null, null, 1, project_id, 1]]`, `/notebooks/view`) with `project_id` tagging on returned items (replacing the empty stub; covered in `tests/test_providers.cpp`).
- Replaced per-chunk blocking HTTP `POST`s in `GeminiSpeechSession` (`src/audio/speech_engines.cpp`) with WebChannel v8 batching (`count=N&ofs=...`), batching `InitRequest` + streaming WAV header into one `POST`, making `push_async` non-blocking via a reactor-native `run_uplink_task` pump (abortable via `bg_cancel_`), and raising Gemini file-transcription chunk size from `8192` to `65536` bytes.
- Capped `GeminiSpeechSession::run_uplink_task` WebChannel v8 batches to `256 KiB` / `16` frames per `POST` (always dequeuing at least one frame) so multi-MB file uploads stream as bounded sequential requests instead of a single oversized body, and added duration-scaled default file-transcription timeouts (`60s`–`300s` when `timeout_ms == 0`) in `transcribe_audio_bytes_async` (`src/audio/speech_engines.cpp`, covered in `tests/test_audio.cpp`).
- Eliminated idle CPU polling/spinning in `Reactor::shared_thread_main()` by sleeping on `ReactorInbox::cv` (or `wait_until` for the earliest software timer) when `active_transfers_` and `raw_sockets_` are both empty, hoisted `extra_fds` outside the reactor poll loops to avoid per-tick allocations (`src/async/reactor.{hpp,cpp}`), and added `WP_INVALID_SOCKET` / `WP_POLL_ERROR` / fast-`CURLE_AGAIN` / fast-timeout spin guards in WebSocket recv/send loops (`src/transport/curl_websocket.cpp`, `src/audio/speech_engines.cpp`).
- Added `@types/node` to `devDependencies` (`package.json`, `package-lock.json`) for TypeScript contract checks.
- Documented the intentional retention of the non-browser Gemini `StreamGenerate` / `batchexecute` transport (`SNlM0e` / `f.sid`, hydrated `r_...`/`rc_...` metadata, `b[96]=1`, `MaZiqc`, WebChannel v8 S3 batching, and low-speed streaming caps) due to Google's newer browser-only anti-bot verification (`BotGuard`/`WAA` — intentionally not bypassed or emulated with a headless browser), along with expected latency/rotation trade-offs (`code=1097`) in `README.md`, `README-TR.md`, and `README-RU.md`.

## [3.2.7] - 2026-12-20

### Fixed

- Emitted `WP_EXTRA_LIB_DIRS` native search paths and Windows transitive system/static libraries (`secur32`, `iphlpapi`, `user32`, plus auto-detected `libzs`/`zlib`/`zs`/`zlibstatic`) directly from `bindings/rust/webaiprovider/build.rs`, removing the need for downstream Rust consumers to inject manual `RUSTFLAGS` on macOS and Windows.

### Changed

- Formatted Rust binding crates and tests under `bindings/rust/` with default `rustfmt` rules (`cargo fmt`), with no behavioral changes.

## [3.2.6] - 2026-12-20

### Fixed

- Sent `temporary_chat_requests_personalization: false` only when creating a new ChatGPT temporary chat (`is_temp && chat_id.empty()`) in `ChatGPTProviderEngine::send_stream_async`, fixing `HTTP 422` (`value_error: temporary_chat_requests_personalization can only be set when creating a temporary chat`) on the 2nd and subsequent messages in temporary chats.

## [3.2.5] - 2026-12-20

### Fixed

- Resolved `parent_message_id` to the originating user prompt node in `ChatGPTProviderEngine::send_stream_async` when retrying (`WP_ACTION_RETRY` / `action="variant"`) against an assistant message ID, fixing empty 200 SSE streams (`StreamError: ChatGPT stream ended before completion`).
- Updated live test helpers to select `supports_temporary`-compatible models for incognito temporary chats (`tools/live_tests/test_messages.py`), use disposable persistent chats for work-mode (`-wm`) models (`tools/live_tests/test_models.py`), and match the renamed `gemini-helium` model ID.

## [3.2.4] - 2026-12-19

### Changed

- Merged ChatGPT's unified work-mode (`/backend-api/tpp/models/?iim=false&include_icons=false`) and standard (`/backend-api/models?iim=false&include_icons=false&is_gizmo=false`) model catalogs in `ChatGPTProviderEngine::list_models_async` (deduplicated by `slug`, filtering internal/alpha placeholders, and skipping the secondary fetch when falling back from `tpp/models`).
- Tagged ChatGPT dynamic and static `ChatGPTModels` entries with context-support metadata (`work_mode`, `supports_temporary`, `supports_project_only`) without adding provider-specific parameters to the generic C ABI or multi-language APIs.

### Fixed

- Failed fast with `WP_ERR_UNSUPPORTED_OPERATION` (`UnsupportedOperationError`) before Sentinel or network requests when a ChatGPT work-mode (`-wm`) model is sent to a temporary chat (`temporary=True`), avoiding HTTP 400 errors and preventing silent model substitution.

## [3.2.3] - 2026-12-19

### Fixed

- Filtered browser cookies using RFC 6265 host matching (`cookie_applies_to_host`) across Chromium SQLite, Firefox SQLite, and CDP extraction in `src/browser_auth.cpp`, preventing sibling subdomain cookies (e.g., `ogs.google.com`, `mail.google.com`) from causing `CookieMismatch` redirects on Gemini.
- Deduplicated extracted cookies by name (`upsert_decoded_cookie`), preferring the most-specific host, newest expiry, and shortest path.
- Inferred browser keyring names from profile paths (`infer_browser_name_from_paths`) when extracting directly from a profile so Brave / `brave-origin` and other Chromium browsers resolve the right OS keyring secret instead of falling back to Chrome.
- Validated Chromium `v10`/`v11` decrypted payloads against `SHA256(host_key)` (for `meta_version >= 24`) and printable ASCII cookie values (`is_valid_cookie_value`), tested all unique libsecret/KWallet key candidates on Linux with winning-key caching, and cleanly skipped `v20` App-Bound Encryption cookies with `WP_ERR_PROFILE_DECRYPTION`.

## [3.2.2] - 2026-12-19

### Fixed

- Added cross-platform runtime CA bundle discovery (`apply_default_ca_bundle`) in `src/transport/curl_transport.cpp` and `src/transport/curl_websocket.cpp` so prebuilt wheels and binaries verify TLS across all Linux distributions, macOS, Android, and Windows without failing with `CURLE_SSL_CACERT_BADFILE` (error 77). Honors `SSL_CERT_FILE`, `CURL_CA_BUNDLE`, and `SSL_CERT_DIR`, enables `CURLSSLOPT_NATIVE_CA` on Windows, and caches distro CA bundle detection once per process via `std::call_once`.

## [3.2.1] - 2026-12-19

### Added

- Added the unified ChatGPT work-mode model catalog endpoint (`GET /backend-api/tpp/models/?iim=false&include_icons=false`) as the primary source in `ChatGPTProviderEngine::list_models_async` with automatic fallback to `/backend-api/models`.
- Added all 12 live unified ChatGPT `-wm` models (`gpt-5.6-sol-wm`, `gpt-5.6-terra-wm`, `gpt-5.6-luna-wm`, `gpt-6-astra-wm`, `gpt-6-sol-wm`, `gpt-6-luna-wm`, `gpt-6.1-sol-wm`, `gpt-6.1-terra-wm`, `gpt-6-2-thinking-wm`, `gpt-6.2-sol-wm`, `gpt-6.2-astra-wm`, `gpt-6.3-astra-wm`) with 5 typed thinking efforts (`min`, `standard`, `extended`, `xhigh`, `max`) across C++20, Python, Rust, and Node.js/TypeScript static catalogs (21 total `ChatGPTModels`).

### Changed

- Renamed Gemini's `56fdd199312815e2` (`Helium4p0` / `Helyum`) mapping and static model definitions from `HYDROGEN` / `gemini-hydrogen` to `HELIUM` / `gemini-helium` (`Gemini 4 Helium`) across C++20, Python, Rust, and Node.js/TypeScript.
- Re-enabled automatic crates.io publishing on `v*` tags in `.github/workflows/crates.yml`.

### Notes

- ChatGPT and Claude requests now consume from their unified account usage quotas, whereas Gemini maintains a separate web quota.

## [3.2.0] - 2026-12-19

### Added

- Expanded C99 ABI (`2.0.0` / `0x20000`) with shared core engines (`details.h`, `models.h`, `store.h`, `pager.h`, and `wp_audio_inspect`) for Markdown link scanning, source/artifact/file-reference extraction, model search/selection resolution, atomic `0600` credential storage, bounded cross-project pagination, and WAV/PCM16 inspection.
- Added the non-blocking **A2 reactor** (`curl_multi_socket_action`, C++20 `Task<T>` coroutines, non-blocking DNS) across `curl_transport` and `curl_websocket`, plus the unified `wp_operation_t` engine, reactor-bound async C99 ABI (`wp_*_async`), `wp_projects_create_with_options` (ChatGPT `memory_share`), and `wp_research_cancel_async`.
- Added the high-level C++20 `WebAIProvider` SDK with `EventBus` and static provider model catalogs.
- Added `EventBus`, static provider model catalogs, and C99 A2 reactor bridges across Python (`asyncio`), Rust (`Reactor`), and Node.js (`libuv` zero-thread async Promises, `wp_operation_*`, and zero-thread `sendStream`), plus `Audio.inspect()` and C99-backed `store`/`details` across all bindings.
- Added CMake install targets for core headers and libraries, `npm run pack:local` host-tarball packaging, and ASan-verified `core_reactor` and `core_operation` CTest suites.

### Changed

- Unified all four native provider engines, Sentinel, and speech-to-text engines onto C++20 reactor coroutines and normalized chat, project, and model catalog schemas directly in C++.
- Unified Rust (`WebAIProvider` / `AsyncWebAIProvider`) and Node.js (`WebAIProvider<P>` with concrete provider subclasses) over the shared C99 A2 engine, matching the Python SDK API design and static typing.
- Rewired Python directly onto `webaiprovider._core` (`_native.py`) and the `asyncio` A2 reactor bridge, separated sync and async provider implementations cleanly, and renamed `AudioCollection` / `AsyncAudioCollection` to `Audio` / `AsyncAudio`.
- Updated `README.md`, `README-TR.md`, `README-RU.md`, and `docs/{en,tr}/*.md` for the v3.2.0 A2 architecture, unified `WebAIProvider` API, and new script layout.
- Reorganized repository scripts: moved per-language test runners to `tests/run_tests_c.sh`, `bindings/python/tests/run_tests.py`, `bindings/rust/tests/run_tests_rust.sh`, and `bindings/nodejs/tests/run_tests_node.sh`, moved packaging/live utilities to `tools/`, relocated live API tests to `tools/live_tests/`, and moved audio fixtures to `fixtures/audio/`.
- Aligned package version requirements across C++, Python, Rust, and Node.js manifests to `3.2.0`.

### Removed

- Removed `scripts/`, dropping it in favor of per-language `tests/` runners and `tools/`.
- Removed offline test execution (`run_tests.py`, `--skip-offline`, `WEBAI_LIVE_SKIP_OFFLINE`) from `tools/run_live_tests.py` so the live runner executes only live provider API scenarios.
- Removed duplicate pure-Python parsers, `flowcoord`, `flowpipeline`, and `orjson` runtime dependencies, legacy Rust async engines, and obsolete Node.js `Client`, `stream.js`, `markdown.js`, `lifecycle.js`, and `run-stream-fixture.sh` modules/docs.

### Fixed

- Preserved provider-supplied terminal `operation_state` in `OperationEngine::push_event` (`src/operation.cpp`) for `WP_EVENT_STATUS_TERMINAL` and added `TimeoutError` (`WP_ERR_TIMEOUT = 10`) mapping in Node.js.
- Fixed `tools/live_tests/support/config.py` `ROOT` depth (`parents[3]`) after relocating `live_tests/` to `tools/`, and fixed `benchmarks/bench_sdk.mjs` to import `streamEvents` from `index.js`.
- Updated live protocol implementations in C++ across ChatGPT (`/backend-api/projects`, file uploads/branching), Claude (`model_selector_config`, `effort:thinking_mode`, inline docs), Gemini (`otAQ7b` model catalog, `StreamGenerate` selector headers/`body[79]`/`body[80]`, per-origin transport reuse), and Grok (`/rest/modes`, `/rest/models`, `PUT /rest/workspaces`).
- Fixed Sentinel VM float formatting, `load_reg_map`, and `try_call_raw` JSON parse error handling.
- Gated `AAAA` DNS lookups (`AF_INET` / `AI_ADDRCONFIG`) and `CURL_IPRESOLVE_V4` on a 60s IPv6 reachability probe, and added Linux KWallet fallback with a 2-second child timeout and `RTLD_NODELETE` `libsecret` loading in `browser-auth`.

## [3.1.0] - 2026-12-17

### Added

- Full C/C++20 native engines across `src/` (`libwebaiprovider`) covering the C++20 ChatGPT Sentinel VM (`src/sentinel/sentinel_vm.{hpp,cpp}`), PCM16/WAV audio normalization + Google S3 protobuf codec + all four provider speech-to-text engines (`src/audio/`, `wp_audio_{open_stream,stream_push,stream_finish,stream_cancel,stream_destroy,transcribe,transcribe_stream}`), `wp_account_verify`, `wp_chats_prepare`, turn `attachments` + `project_id` + `tool_timeout_ms`, `wp_projects_{list_chats,options}`, Deep Research lifecycle (`wp_research_{start,approve,poll,cancel}`), and `wp_sentinel_runtime_*`.
- Native interactive browser login (`wp_browser_login_interactive`) and one-call `wp_account_t*` builders (`wp_browser_account_from_{browser,cdp,login}`) in `src/browser_auth.cpp` exposed across C (`browser_auth.h`), Python (`WebAIAccount.from_{cookies,browser,cdp,login,store}` + `list_profiles`), Rust (`Account::from_{shared_cookies,store,file}` + `webaiprovider_browser_auth::prelude::*` `list_profiles` & `from_{browser,cdp,login}{,_async}` on `Account`/`Client`/`AsyncClient`), and Node.js (`Account.from{Cookies,Store,Browser,Cdp,Login}` + `listProfiles` & `WebAIProvider.from{Store,Browser,Cdp,Login}` with lazy `@webaiprovider/browser-auth` loading).
- Universal C/C++ core operations across all 4 providers (`WP_ACTION_EDIT`/`WP_ACTION_RETRY` in `wp_chats_send_stream`, `wp_chats_move_to_project`, `wp_chats_download_resource`, `wp_projects_{get,create,update,delete}`, and `wp_projects_attachments_{list,upload,delete}`) with full C++20 `webaiprovider.hpp` wrappers and ASan/Release test coverage.
- Python-grade ergonomic Rust SDK (`Runtime::shared()`, `Client::from_cookies` / `AsyncClient::from_cookies`, fluent `ChatSendBuilder`/`AsyncChatSendBuilder` with `attachment`/`project_id`/`tool_timeout_ms`, `ChatHandle`/`AsyncChatHandle`, `AudioStream`/`AsyncAudioStream`, `SentinelRuntime`, `verify_account`, `chats.prepare`, `projects.{list_chats,options}`, `research.{start,approve,poll,cancel}`, typed `Response`/`ChatPage`/`ModelCatalog`/`ProjectInfo`/`ProjectOptions`/`AttachmentInfo`/`AudioLimits`/`TranscriptionResult`/`ResearchSession`/`DownloadedResource`, and `MemoryCredentialStore`/`FileCredentialStore`).
- Python-grade TypeScript-first Node.js SDK (`WebAIProvider` with `EventEmitter` lifecycle/stream hooks, `Symbol.asyncDispose`, native `AbortSignal` → `CancelToken` bridging, `AudioStream`, `SentinelRuntime`, `verifyAccount`, `chats.prepare`, `projects.{listChats,options}`, `audio.{openStream,transcribe,transcribeStream}`, `research.{start,approve,poll,cancel}`, `attachments`/`projectId`/`toolTimeoutMs`, typed `Chat`/`Project`/`Response`/`ModelCatalog`/`AudioLimits`, and `MemoryCredentialStore`/`FileCredentialStore`).
- Unified cross-language test runners (`./run_tests.sh`, `./run_live_tests.sh`, `scripts/run_tests_c.sh`, `scripts/run_tests_rust.sh`, `scripts/run_tests_node.sh`) and expanded C/C++ native contract & provider test coverage across `tests/test_sentinel.c`, `tests/test_cpp_core.cpp`, `tests/test_transport.cpp`, and `tests/test_providers.cpp` (reading `fixtures/` directly, covering provider limit errors, tools, auth failures, and capabilities).
- OIDC Trusted Publishing automation for npm (`publish` job in `.github/workflows/npm.yml`) and crates.io (`.github/workflows/crates.yml`), plus PyPI `browser-auth` extra (`webai-provider[browser-auth]`) and 5-platform `webaiprovider-browser-auth` wheel/sdist publishing in `wheels.yml` and `release.yml`.

### Changed

- Standardized package distribution names across PyPI (`webai-provider` + `webaiprovider-browser-auth` via `webai-provider[browser-auth]`), crates.io (`webai-provider` + `webai-provider-browser-auth`), and npm (`webai-provider` + `@webai-provider/browser-auth`), preserving `webaiprovider` code/FFI namespaces (`libwebaiprovider`, `import webaiprovider`, `use webaiprovider::*`) while aligning CI, Trusted Publishing workflows, and bilingual docs.
- Flattened `src/` by removing `src/browser_auth/README.md`, moving `src/browser_auth/browser_auth.cpp` to `src/browser_auth.cpp`, and moving all `src/core/*` modules directly under `src/` (updating CMake, `#include` paths, packaging manifests, Rust crate staging, and docs).
- Converted `bindings/python/webaiprovider/` into a pure thin API facade over `webaiprovider._core` (`_native_adapter.py`) and `webaiprovider_browser_auth._native`, removing all duplicated pure-Python provider clients, HTTP/WebSocket transports, audio engines, Sentinel VM/solver code, browser SQLite/CDP/login implementations, and removing `curl-cffi`, `lz4`, and `browser-cookie3` dependencies while keeping the public Python API and `EventBus` completely unchanged.
- Updated `MANIFEST.in`, `.github/workflows/ci.yml`, `.github/workflows/wheels.yml`, `README*.md`, and bilingual `docs/{en,tr}/*.md` to reflect native-required builds and full 4-language parity.
- Moved `run_tests.py` and `run_live_tests.py` into `scripts/` (with updated `.github/workflows/ci.yml` and `README*.md` commands) and removed provider protocol, limit error, audio, core, and C-core-duplicative Python tests from `bindings/python/tests/`, leaving focused Python interface, contract, typing, bridge, and live tests.
- Flattened `bindings/python/browser-auth/` by removing the extra `webaiprovider_browser_auth/` nesting (`__init__.py` mapped via `package-dir`), added CMake auto-build + `WP_REQUIRE_NATIVE` + Windows/macOS library handling in `bindings/python/browser-auth/setup.py` and `setup.py`, and refreshed `README*.md` badges and install guides.

### Fixed

- Start a fresh request when all previous callers have cancelled, even while the old request is still unwinding. Avoid per-waiter tracking allocations and move the result to its last reader.
- Skip full cache sweeps until an entry can expire, prevent byte-counter overflow and account for the size of Gemini continuation metadata.
- Share model responses and error details between concurrent ChatGPT and Claude readers. Keep a valid catalog on a failed refresh, isolate reopened sessions and avoid redundant caching of built-in Gemini and Grok catalogs.
- Buffer fragmented JSPB payloads without repeatedly copying prior chunks in the Python fallback. Enforce the native decoder's ten-digit ASCII length limit and report truncated frames.
- Prevent native SSE and JSPB decoders from rejecting small frames when configured with near-maximum size limits.
- Restrict download credentials across redirects and ports, limit Gemini cookie sharing to approved HTTPS media hosts and hide signed URLs from download source representations.
- Assemble Python downloads in a bounded buffer without retaining all input chunks until the final join.
- Scan ASCII runs in native JSPB streams in blocks while preserving UTF-8 validation and UTF-16 frame boundaries.
- Decode fragmented UTF-8 lines directly from the shared buffer in synchronous and asynchronous Python streams.
- Removed obsolete `curl_cffi` imports and third-party logger configuration from `bindings/python/tests/live/support/{context,case}.py`, mapping live timeout detection onto native `TimeoutError` and `WebAIProviderError` messages so CI `checks` and `package` wheel/sdist discovery pass cleanly.
- Temporarily paused the automatic `v*` tag trigger in `.github/workflows/crates.yml` pending the crates.io 24-hour name-reuse cooldown.

## [3.0.1] - 2026-12-15

### Added

- Multi-platform prebuild loader and CMake source fallback installers (`bindings/nodejs/{webaiprovider,browser-auth}/install.js`, `binding.gyp`) plus 5-platform Node-API CI packaging (`.github/workflows/npm.yml`) for `webaiprovider` and `@webaiprovider/browser-auth`.
- Standalone CMake vendor packaging (`scripts/package_rust_crates.py`, updated `bindings/rust/*/build.rs` and `Cargo.toml`) so `webaiprovider` and `webaiprovider-browser-auth` build cleanly from published `crates.io` archives.
- RFC 6455 raw WebSocket fallback (`src/core/transport/curl_websocket.{hpp,cpp}`) over OpenSSL + `curl_easy_send`/`curl_easy_recv` when `libcurl` lacks `ws://` protocol support (such as macOS system `libcurl`).

### Fixed

- **CMake / SQLite3 (`cmake/Dependencies.cmake`)** — Support `SQLite::SQLite3` imported target alongside `SQLite3::SQLite3` and fallback variables when building desktop addons across CMake versions (`Ubuntu 24.04 ARM64`).
- **Windows MSVC builds (`cmake/CompilerFlags.cmake`, `CMakeLists.txt`, `src/core/providers/claude_provider.cpp`, `binding.gyp`)** — Define `WIN32_LEAN_AND_MEAN`, `NOMINMAX`, and `_CRT_SECURE_NO_WARNINGS` for `/W4 /WX`, link `crypt32`/`ws2_32` for Windows targets, resolve `claude_provider.cpp` variable shadowing warning (`C4456`), and pass MSVC `AdditionalLibraryDirectories` / system `.lib` dependencies cleanly in `binding.gyp`.
- **Linux ARM64 GCC 13 (`src/core/sentinel/pow.c`)** — Zero-initialize `quad[4]` in `fnv1a_b64_tail_hash` to satisfy `-Werror=maybe-uninitialized`.

## [3.0.0] - 2026-12-15

### Added

- Shared **C++20 + C99 ABI native core (`libwebaiprovider`)** alongside multi-language SDKs under `include/webaiprovider/` (`abi.h`, `errors.h`, `types.h`, `transport.h`, `webaiprovider.h`, `webaiprovider.hpp`) and `src/core/`:
  - Cooperative cancellation (`CancelToken` parent/child tree), `SingleFlight`, `LatestCoordinator`, `KeyedLimiter`, `BoundedCache`, `Pipeline`, client lifecycle state machine, origin cookie policies, and deterministic SHA-256 session fingerprinting.
  - Native C99 Sentinel PoW/FNV-1a/XOR library (`src/core/sentinel/`) and optional `browser_auth` C ABI header (`include/webaiprovider/browser_auth.h`).
  - Native transport, compression, and JSON engine built on `libcurl` (`curl_multi_poll` + `curl_multi_wakeup` cancellation, shared `CURLSH*` pooling, DNS-pinning SSRF guard, per-transport rate-limit tracking, `curl_ws_*` WebSocket client), `yyjson`, and bounded `lz4`.
  - Native C++20 provider engines (`chatgpt`, `claude`, `gemini`, `grok` + factory) implementing session verification, `SingleFlight` model catalogs, conversation CRUD, branching, projects, audio limits, incremental SSE/JSPB/NDJSON streaming, and domain error classification.
  - Native desktop `browser_auth` C++20 library (`libwebaiprovider_browser_auth` in `src/browser_auth/` behind `include/webaiprovider/browser_auth.h` with `WP_BUILD_ADDONS=OFF` mobile exclusion): Chromium `Local State` & Firefox `profiles.ini` discovery, isolated SQLite snapshot cookie extraction (`v10`/`v11`/DPAPI decryption), and loopback Chrome DevTools Protocol WebSocket cookie extraction reusing core's `wp_ws_*` transport.
- **Rust SDK & Add-on crates (`Cargo.toml`, `bindings/rust/`):** Flattened single-crate `webaiprovider` (with `webaiprovider::sys` FFI bundled alongside `Clone + Send + Sync + Debug` handles `Runtime`, `Account`, `CancelToken`, sync `Client`, zero-dependency runtime-agnostic `AsyncClient` + `ChatStream` backed by an elastic worker pool and `CancelToken` drop-abort, `chats`/`models`/`projects`/`audio`/`research`, `SseDecoder`, `JspbDecoder`, LZ4, `Retry-After`), optional sync & async `webaiprovider-browser-auth` (`bindings/rust/browser-auth`), and workspace integration tests (`bindings/rust/tests/`).
- **Node.js SDK & Add-on (`package.json`, `binding.gyp`, `bindings/nodejs/`):** Pure-C99 Node-API v8 `webaiprovider` SDK (libuv non-blocking async Promises, `async function* stream()`, TypeScript declarations, error taxonomy) and optional `@webaiprovider/browser-auth` add-on (`bindings/nodejs/browser-auth`).
- **CPython native bridge & add-on:** Pure-C99 CPython extension `webaiprovider._core` (`bindings/python/webaiprovider/_core.c`) + `_native_bridge.py` and optional desktop `webaiprovider-browser-auth` extension (`bindings/python/browser-auth/`).
- **Multi-language documentation (`README*.md`, `docs/en/*`, `docs/tr/*`):** Unified English and Turkish guides plus EN/TR/RU root READMEs presenting shared workflows in **C (`C99 ABI`) → Python → Rust → Node.js** order alongside Mermaid architecture diagrams, surface-parity matrices, and full per-language API references.
- Per-language test directories: C99/C++20 tests under `tests/` (`sentinel_c99`, `core_c99_abi`, `core_cpp20`, `core_transport`, `core_providers`, `addon_browser_auth`), comprehensive Python unit & opt-in live suites under `bindings/python/tests/`, Node.js suites under `bindings/nodejs/tests/`, and Rust integration tests under `bindings/rust/tests/`.
- Cross-compilation CMake presets (`cmake/toolchains/{android-ndk,ios}.cmake`), bilingual architecture guides (`docs/{en,tr}/native-core.md`), multi-language CI checks (`ci.yml` covering Python, C/C++ ASan/Release, Rust, Node.js, and Pyright), and native `webaiprovider._core` wheel compilation in `wheels.yml` (Linux & macOS).

### Changed

- Relocated the Python package to `bindings/python/webaiprovider/` (`pyproject.toml`, `setup.py`, `MANIFEST.in`, `run_tests.py`) and updated `setup.py` to build optional `webaiprovider._core` alongside `webaiprovider.providers.chatgpt.sentinel._native` while preserving full pure-Python compatibility.
- Wired Python hot paths (`SSEFrameDecoder`, `JSPBFrameDecoder`, `parse_retry_after`, `session_fingerprint`, Firefox `.jsonlz4` decompression, and optional `webaiprovider_browser_auth` cookie extraction) to delegate transparently to native C99 extensions when compiled, falling back cleanly to pure Python.
- Hardened live `ImageGenerationTool` tests (`bindings/python/tests/live/test_tools.py`) to retry once in a fresh chat with an explicit image-tool prompt if any image-capable provider omits image artifacts on the first turn.
- Replaced the legacy Python/`pyperf` benchmark suite (`run_benchmarks.py`, `benchmarks/*.py`, `benchmark` optional extra) with a modular pure-C99 benchmark and invariant verification suite (`benchmarks/{main,bench_common,bench_core,bench_transport,bench_providers,bench_concurrency,bench_browser_auth}.c`, `wp_benchmarks` CMake target, and `native_benchmarks_smoke` CTest target).
- The native and Python JSPB decoders process batches without copying the remaining input after each frame. The native SSE decoder also uses fewer temporary buffers.
- Grok skips markup parsing for plain text and scans only newly received bytes for line breaks in partial NDJSON records.
- Rust incremental streams reuse the worker pool. `next()` and `try_next()` share the same polling logic and release the cancellation handle when the terminal result is consumed.
- Node.js bounds the native event queue and copies each event once. Reading `Account.id` or `Account.provider` no longer computes a session fingerprint.

### Fixed

- **Streaming** — All four native providers report `WP_ERR_CANCELLED` when a callback stops at the final events. Claude preserves errors in the last buffered frame. Claude and Gemini avoid caching incomplete continuation data.
- **Decoding** — Native SSE decoding matches Python’s handling of malformed UTF-8. The Python decoder resets event state before yielding, so stopping iteration early cannot leak completed fields into the next event.
- **Cancellation** — Cancelling a parent still reaches its descendants after an intermediate token is dropped. Late cancellation callbacks can no longer wake a curl handle after it returns to the pool.
- **HTTP** — A GET request with a body keeps its method instead of being sent as POST. Buffered and streaming requests now share header, cookie and buffer validation. Pre-cancelled requests stop before calling a custom transport.
- **Rate limits** — The transport rounds remaining cooldowns up to the next millisecond and prevents large `Retry-After` values from overflowing the deadline.
- **Python** — `FeatureUnavailable` identifies the affected capability across all 22 native capabilities. Unknown codes no longer default to chat. Native content errors raise `ContentError`.
- **Rust** — Streams propagate cancellation token creation failures. Callback panics are caught before they cross the C ABI.
- **Node.js** — Breaking out of `chats.stream()` or returning `false` from a `sendStream()` callback stops that stream without cancelling sibling requests. Callback exceptions retain their original values.
- **Node.js** — Clients honor `proxyUrl`. Invalid stream options raise `TypeError` before sending. If native work cannot be created or queued, the promise rejects and resources are released.
- **Audio** — The C API identifies transcription as the unsupported capability when opening a live audio stream. The guides now distinguish audio limit queries in all four SDKs from live transcription in Python.

### Packaging

- Python and Rust rebuild their bindings when linked static libraries change. The Rust browser add-on declares a version for its core dependency so both crates can be packaged together.
- The Python desktop add-on includes the C headers required to build from its source distribution. A failed native build with the static libraries present now fails the build instead of producing an incomplete wheel.
- The npm package includes TypeScript error declarations and supports named ES module imports. The desktop add-on resolves headers and shared errors from the installed core package and excludes local build artifacts.
- Running `npm install` in a source checkout preserves existing CMake release libraries. The installation guides explain how to locate the matching native libraries with `WP_CORE_LIB_DIR`.

## [2.3.1] - 2026-12-13

### Changed

- Use Gemini S3 `intelligent-dictation` recognition service (`GEMINI_S3_SERVICE`) with `encode_s3_init_request()` flags (`field 2 = 0` and `S3RecognizerInfo` `field 41 = 1`) so live streaming emits word-by-word `partial` transcription events in real time instead of buffering until `finish()`.
- Coalesce trickle PCM16 chunks in `_AsyncGeminiSession` (`_uplink_loop`) and `_SyncGeminiSession` (`_uplink_worker`) into `~240 ms` / `8 KiB` batches over a dedicated uplink HTTP session (`_uplink_http`) running concurrently with the WebChannel downlink stream, eliminating sequential POST backlogs on `send()` and `finish()`.

### Fixed

- Exclude the backslash character properly inside the ChatGPT Sentinel VM regex character class in `webaiprovider/providers/chatgpt/sentinel/vm.py`.

## [2.3.0] - 2026-12-12

### Added

- Add zero-dependency speech-to-text / audio transcription (`provider.audio` and `Capability.TRANSCRIBE`) across **ChatGPT**, **Claude**, **Gemini**, and **Grok** for both `AsyncWebAIProvider` and `WebAIProvider`:
  - Shared `AsyncAudioCollection` / `AudioCollection` (`webaiprovider.resources.audio`) exposing `limits`, `inspect()`, `validate()`, `transcribe()`, `transcribe_stream()`, and stateful `session()` (`AsyncTranscriptionSession` / `TranscriptionSession`) with `AudioFormat`, `AudioInfo`, `AudioLimits`, `TranscriptionEvent`, `TranscriptionResult`.
  - Shared PCM16/WAV inspection, magic-byte container detection (`WAV`, `WEBM_OPUS`, `OGG_VORBIS`, `OPUS`, `MP4_AAC`), stereo-to-mono downmixing, linear PCM resampling, WAV encoding, and `curl_cffi` WebSocket adapters in `webaiprovider.transport.audio`.
  - Provider-specific typed audio collections in each provider's `speech.py` (`ChatGPTAudio`/`AsyncChatGPTAudio`, `ClaudeAudio`/`AsyncClaudeAudio`, `GeminiAudio`/`AsyncGeminiAudio`, `GrokAudio`/`AsyncGrokAudio`):
    - **ChatGPT**: `wss://chatgpt.com/backend-api/dictation/stream` (and `v2/stream`), `openai-bearer.<token>` subprotocol, base64 PCM16 `audio.append`, revision-ordered utterance merger, `300 s` TTL / `4 MiB` / `30 s` utterance limits.
    - **Claude**: `wss://claude.ai/api/ws/speech_to_text/voice_stream`, `linear16`/`opus` frames, keepalive messages, `600 s` limit, cumulative `"data"` snapshot handling, and automatic single redial without `speech_backend` on close code `4421`.
    - **Gemini**: WebChannel v8 + pure-Python S3 protobuf encoder/decoder (`beyond-a2a-recognizer`), `SAPISIDHASH` auth + `VVlN6d` / `QrtxK` bootstrap extraction, automatic 16 kHz mono WAV resampling, `210 s` / `30 s` silence limits, `zh-TW`/`zh-HK` normalization.
    - **Grok**: `wss://grok.com/ws/v1/stt`, raw PCM16 frames, `grok-voice-transcribe-2.0` / `grok-stt-2-fast`, auto-detected language, no client duration cap.
  - Shared error types `AudioValidationError(ContentError)` and `TranscriptionError(WebAIProviderError)`.
  - New documentation guides (`docs/en/audio-and-transcription.md`, `docs/tr/audio-and-transcription.md`) with `v2.3.0` version notes, fixed sequential Prev/Next documentation navigation links across chapters `07`–`08`, and updated API reference, provider comparison, and README limit summaries.
  - Spoken English WAV live audio fixture (`tests/live/fixtures/sample_en.wav`), full async/sync live audio suite (`tests/live/test_audio.py`), and `WEBAI_LIVE_DEEP_RESEARCH=plan` short-plan mode in `tests/live/test_tools.py`.

### Changed

- Clarify in `README.md`, `README-TR.md`, and `README-RU.md` top notes that available models, features, and usage limits depend on your web AI subscription and account tier.
- Pin cached DNS addresses and configure IPv4 preference via `_async_prepare_curl_session` / `_prepare_curl_session` for audio WebSocket sessions (`open_async_ws` / `open_sync_ws`) and Gemini sync/async speech HTTP sessions, eliminating async c-ares resolution timeouts and redundant lookups.

### Fixed

- Classify ChatGPT HTTP `413` / `400` and SSE `context_length_exceeded`, `conversation_limit`, and short plain-text follow-up `message_length_exceeds_limit` errors on existing conversations as `ChatRateLimit` instead of `PromptTooLong`.
- Retain ChatGPT `role="tool"` `content_type="multimodal_text"` image responses in `_ChatGPTSSEProcessor` and mark `final_seen` when visible so `ImageGenerationTool` streams followed by hidden empty assistant turns no longer raise incomplete-stream `ChatGPTError`.
- Remove the invalid `trust_env=False` keyword from `curl_cffi` `ws_connect()` calls in `webaiprovider.transport.audio` (already configured on the owning `Session`/`AsyncSession`).
- Parse Gemini S3 `decode_s3_response` live wire frames where `bfno=1` is present and `bfno=2` (`bgn_status`) is omitted, and cancel `resp.astream_task` cleanly on async `_close_http()` so session `cancel()` finishes immediately instead of waiting for downlink read timeout.
- Stop passing a redundant default `chunk_size` inside `_NativeDownloadResponse.iter_bytes()` (`webaiprovider.transport.downloader`) so artifact/image downloads do not emit `CurlCffiWarning`.
- Align `responses.retry.middle` and Claude UUIDv7 text matching in `tests/live/test_messages.py` (`_find_streamed_turn`) when REST history merges or splits multi-block tool turns.

## [2.2.3] - 2026-12-09

### Fixed

- Send a valid partial JSPB stream frame in `test_cancellation_aborts_an_actual_stalled_http_transfer` (`tests/test_gemini.py`) so fast chunk delivery before task cancellation no longer races with `FrameDecodeError` on macOS CI.
- Parse Gemini's updated `otAQ7b` (`GetUserStatus`) response field 25 (`body[24]`) for model policy, host filtering, upsell exclusion, and thinking level configurations instead of relying on the removed `ViewerRpcs.getUserStatus` GraphQL query (`Gemini model policy could not be retrieved`), preserving GraphQL fallback for older payloads.

## [2.2.2] - 2026-12-06

### Fixed

- Attach a done callback to `AsyncMessageOperation._stream_task` so cancelled or failed stream operations whose `TerminalStatus` is consumed via `stream()`/`cancel()` without directly awaiting the operation do not emit `Task exception was never retrieved` warnings to `stderr`.

## [2.2.1] - 2026-12-06

### Added

- Add `ChatRateLimit` (`code="chat_rate_limit"`) exported alongside `RateLimited` as pure shared error symbols with standardized English messages (`provider`, `message_submitted`).
- Add `PromptTooLong` (`code="prompt_too_long"`) shared error symbol mapped from HTTP `413` in transport and ChatGPT, and provider-local prompt length errors in ChatGPT, Claude, and Grok.
- Map Gemini `StreamGenerate` rejection code `1037` to `RateLimited(provider="Gemini")` and Grok `"The conversation is too long..."` / context limit errors to `ChatRateLimit(provider="Grok")`.

### Changed

- Restore `lz4>=4.4.5,<5` (`lz4.block.decompress`) for Firefox `recovery.jsonlz4` session decompression and remove the temporary custom pure-Python LZ4 decoder (`browser-cookie3` already requires `lz4`).
- Standardize `RateLimited` messages and keep provider-specific rate/chat limit detection strictly inside each provider (`chatgpt`, `claude`, `gemini`, `grok`).

## [2.2.0] - 2026-12-05

### Added

- Add `default_browser()` (`WebAIAccount.default_browser()`) to resolve the OS default browser into canonical browser identifiers.
- Add `extract_cookie_map()`, `session_fingerprint()` (`WebAIAccount.fingerprint_for()`, `account.session_fingerprint()`, `account.same_session()`) to extract normalized cookie maps (including ChatGPT `headers.Cookie` payloads) and compute deterministic fingerprints over persistent auth cookies without rotating noise cookies.
- Add `login_browser_session()` (`WebAIAccount.from_login()`) to launch an isolated temporary Chromium profile with CDP debugging and capture provider session cookies interactively (bypassing offline cookie encryption such as Windows v20 App-Bound Encryption).

### Changed

- Replace the `lz4` C-extension dependency with a bounds-checked pure-Python LZ4 block decompressor in `webaiprovider.accounts.profiles` for Firefox `recovery.jsonlz4` session files, eliminating native compilation failures on Windows / Python 3.15+.

## [2.1.7] - 2026-12-05

### Fixed

- Include Microsoft Edge profiles in `list_all_profiles()` and accept `browser="edge"` in profile lookups. Callers can pass the browser and profile IDs returned by discovery directly to `default_profile()` or `WebAIAccount.from_browser()`.
- Resolve explicit profile selectors case-insensitively, checking exact IDs first, then exact display names, prefixes, and substrings. If multiple profiles match at the best available level, raise `ProfileNotFoundError` so a shared name or partial match cannot silently select a different browser profile.

## [2.1.6] - 2026-12-04

### Added

- Support multi-profile discovery (`list_profiles(browser=None)`, `list_all_profiles()`), profile metadata (`id`, `name`, `browser`, `is_default`) on `BrowserProfile`, and explicit `profile=` selection in `default_profile()` and `WebAIAccount.from_browser()`.
- Add `arc` (`company.thebrowser.browser`) Chromium profile support and macOS Safari multi-profile (`WebKit/WebsiteDataStore/<UUID>`) discovery.

### Fixed

- Fall back sequentially across detected browser profiles when importing cookies without an explicit `profile`, and prevent Firefox multi-install / multi-profile setups from failing with `"Could not identify the default profile"`.

## [2.1.5] - 2026-12-04

### Fixed

- Include `conversation_mode: {"kind": "gizmo_interaction", "gizmo_id": <project_id>}` alongside `gizmo_id` in `BaseChatGPTClient.create_conversation_body()` and `_finalize_send_payload()` so new project chats are created directly inside the target ChatGPT project.

## [2.1.4] - 2026-12-03

### Changed

- Reduce stream event translation overhead and reuse the latest cumulative thinking snapshot.

### Fixed

- Restore ChatGPT history tool messages as `ToolPart`, preserving their sources and artifacts, and exclude hidden internal messages from public text blocks.
- Route text-bearing `multimodal_text` tool outputs into `ToolEvent` / `ToolPart` rather than `OutputDelta`, bound tool text previews to 512 characters, and emit a single compact tool summary per streamed message.

## [2.1.3] - 2026-12-03

### Added

- Add `ToolPart` (`ResponsePart` subclass) and `ToolEvent` (`OperationEvent.TOOL_EVENT`) across the streaming relay, accumulator, and ChatGPT SSE/post-send pipelines to expose tool, connector, and `chatgpt_sdk` invocations/outputs with `tool`, `role`, `text`, `delta`, `content_type`, `recipient`, and `metadata`.

### Fixed

- Route ChatGPT `role="tool"` (excluding multimodal image outputs) and assistant tool calls outside private analysis into `ToolEvent` / `ToolPart`, keeping connector payloads out of `OutputDelta`.
- Preserve ChatGPT tool part order in streamed and confirmed responses, and handle unexpected metadata shapes without interrupting otherwise readable messages.
- Ignore numeric `Retry-After` values that cannot be represented as a float.

### Changed

- Decode complete lines directly from the incoming chunk in Grok streams to avoid copying through the partial-line buffer.

### Removed

- Remove two unused helpers for filtering attachments and extracting Gemini images.
- Remove support for shared live-test cleanup journals. Each provider uses its own journal, and an existing shared journal blocks live tests until it is recovered manually.
- Exclude benchmarks and the standalone Sentinel C test from source distributions.

## [2.1.2] - 2026-11-29

### Fixed

- Serialize saved-session deletion with concurrent writes so an in-progress save cannot restore a forgotten session.
- Preserve response metadata and timing when the state of a Deep Research response changes.
- Stop scheduling Deep Research polling requests once the polling deadline has passed.
- Handle missing asset IDs and malformed MIME metadata in ChatGPT generated images without interrupting the response.
- Raise a framing error when a JSPB length marker cannot be converted to an integer.

### Changed

- Reduce temporary copies when decoding complete SSE lines and reject oversized retry values before inspecting their digits.
- Reduce per-message work when reading history by reusing action tuples and skipping empty file-reference traversal.
- Reduce temporary strings when counting ASCII and mixed Unicode JSPB payload units.

## [2.1.1] - 2026-11-28

### Added

- Extract inline Gemini Canvas (`immersive_entry_chip` / `cand[30]`) and code-execution generated file (`[file-tag: code-generated-file-...]` / `cand[12]["59"]`) artifacts across live `StreamGenerate` and `hNvQHb` history, stripping chip and file-tag placeholders from visible text.

### Fixed

- Skip `image_asset_pointer` media dicts in ChatGPT `text_from_parts()` so raw asset JSON is not emitted into `TextPart` text.
- Allow `contribution.usercontent.google.com` in Gemini `valid_media_url()`, attach `(__Secure-1PSID, __Secure-1PSIDTS)` cookies (omitting `OSID`) for generated file downloads, and deduplicate Gemini history `Attachment` and `metadata["files"]` artifact IDs.

## [2.1.0] - 2026-11-28

### Added

- Add explicit per-request tool contracts (`Tool`, `WebSearchTool`, `ImageGenerationTool`, `DeepResearchTool`) and `tool=` / `tool_timeout=` parameters across `ask()`, `stream()`, and `responses.create()` with pre-request capability validation (`Capability.WEB_SEARCH`, `Capability.IMAGE_GENERATION`, `Capability.DEEP_RESEARCH`), raising `FeatureUnavailable` or `UnsupportedOperationError` on invalid combinations.
- Add Gemini-specific `GeminiDeepResearchTool` and `DeepResearchSources` (`WEB`, `CHAT`, `WEB_AND_CHAT`), enforcing rejection on generic `WebAIProvider` / `AsyncWebAIProvider` facades while defaulting generic `DeepResearchTool` on Gemini to `WEB_AND_CHAT`.
- Add `Response.research` (`ResearchState`), `ResearchPlan`, `ResearchStatus`, `OperationEvent.RESEARCH_PLAN_READY` (`ResearchPlanReady`), `OperationEvent.RESEARCH_PROGRESS` (`ResearchProgressEvent`), and `response.start_research()`, `pause_research()`, `cancel_research()`, and `wait_research()`, backed by adaptive sync/async polling (`poll_until` / `async_poll_until`).
- Add `Source.cited`, inline `Artifact` helpers (`read_bytes()`, `read_text()`, `save()`, `files_from`), generated image artifacts (`image/png` on ChatGPT via `image_asset_pointer`, `image/jpeg` on Gemini, `generatedImageUrls` on Grok), and Deep Research Markdown report artifacts (`text/markdown`), allowing image-only responses with empty `parts`.
- Add `WebSearchTool`, `ImageGenerationTool`, and `DeepResearchTool` support on ChatGPT (with MCP polling) and Gemini, `WebSearchTool` and `ImageGenerationTool` support on Grok, and `Capability.WEB_SEARCH` support on Claude (treating `WebSearchTool()` as a no-op since `web_search_v0` is enabled by default).
- Add bilingual `07 · Tools and Deep Research` guides (`docs/en/tools-and-deep-research.md`, `docs/tr/tools-and-deep-research.md`), update `docs/{en,tr}/` cross-references and `README*.md`, and expand offline tool/typing/AST tests alongside `tests/live/test_tools.py`.

### Changed

- Deduplicate shared research response builders (`with_research_status`, `build_research_response`) across providers (`webaiprovider/resources/response/research.py`).
- Restore `BardFrontendService/StreamGenerate` for Gemini generation without BotGuard and remove the experimental `processSession` WebChannel modules (`proto.py`, `webchannel.py`).

### Fixed

- Add `Sec-Fetch-*` headers for Gemini requests and allow empty `hNvQHb` RPC responses (`decode_rpc_response(..., allow_empty=True)`).
- Parse Gemini Deep Research plan metadata and steps from `cand[12][0]["56"]`.
- Handle ChatGPT SSE `role == "tool"` frames for `multimodal_text` (`image_asset_pointer`) image generation responses and `chatgpt_sdk` (`venus_plan`) Deep Research frames, and run ChatGPT live image generation tests in non-temporary chats.

### Security

- Support SSRF-safe 302 redirect resolution for Google media downloads (`googleusercontent.com` / `lh3.google.com`) in `webaiprovider/transport/downloader.py`, applying public-network validation and DNS pinning to each redirect hop.

## [2.0.0] - 2026-11-24

### Added

- Add bilingual documentation (`docs/en/` and `docs/tr/`) covering installation, streaming, models, projects, events, transport, error handling, and a reference for common API calls.
- Expose ordered thinking and visible response blocks through `response.parts`, materializing `response.parts` at `GenerationEnd` across all providers.
- Expose normalized stream events for answer text, thinking updates, sources, artifacts, generation end, remote verification, resolved content, and terminal outcomes, supporting incremental `operation.stream()`, cancellation, `operation.wait()`, and `wait_for` resumption after a specific event.
- Add explicit sync and async `chat.prepare()` to warm provider continuation state under the chat lock.
- Export `ClaudeChat`, `GeminiChat`, and `GrokChat` from the package root, and expose the blocking Gemini notebook reader as `GeminiNotebooks` from the Gemini package.
- Attach local files such as PDFs to Gemini notebooks through project attachments in selection order and remove them with the existing source deletion operation.
- Expose provider lifecycle state, native FlowEvent event buses, and operation hooks, emitting `chat.prepared`, `chat.created`, `collection.read.completed`, and `collection.changed` with scoped, normalized identities.
- Add `chats.get_with_responses(id, limit=...)` and `chats.get(id, metadata_only=True)` to both APIs, allowing Grok to read metadata without loading message history and letting callers open recent responses in one history load.
- Expose origin-scoped `provider.transport` for advanced HTTP requests and streams, with custom transport injection for supported configurations.
- Add an optional C extension for parts of ChatGPT's Sentinel runtime, keeping the pure-Python implementation available as fallback.
- Add an offline `pyperf` benchmark suite (via the `benchmark` optional extra) for history, pagination, bounded workers, HTTP buffering, blocking transport, and SSE/JSPB framing.
- Add tag-triggered PyPI Trusted Publishing and wheel builds for CPython 3.10–3.14 on Linux and macOS (x86-64 and ARM64) and Windows (x86-64), including sdist C sources and post-install extension smoke checks.

### Changed

- Rename the Python import package from `webai_provider` to `webaiprovider` (PyPI distribution remains `webai-provider`), ship inline `py.typed` metadata, and use `webaiprovider.__version__` (`2.0.0`) as the package version source.
- Rename core public classes to explicit `WebAI*` names (`WebAIAccount`, `BaseWebAIProvider`, `WebAIProvider`, `AsyncWebAIProvider`, `WebAIProviderType`, `WebAIProviderError`, and provider-specific `*WebAIProvider` facades), defining `BaseWebAIProvider` as an abstract class with typed chat, project, and model collections.
- Replace the v1.3 `ProviderClient` API with account-scoped `WebAIProvider(account)` and `AsyncWebAIProvider(account)`, supporting `open()`/`close()`, `with`/`async with`, and native calling-thread execution across all four synchronous providers without starting a background event loop.
- Replace `chat.messages` with `chat.responses` (`create()`, `list()`, `chat.ask()`, `chat.stream()`), `response.message.edit()`, and `response.retry()`, grouping provider output blocks from a turn into one `Response` (`response.text` and `response.parts`).
- Manage project files and text sources with `project.attachments.create()`, `list()`, and `delete()`, manage message attachments with a local `Attachments` collection (`create()`, metadata-only `update()`, `delete()`), move chats with `chat.move_to(project | None)`, and accept `memory_share=False` on ChatGPT project creation.
- Preserve concrete provider and resource types across blocking and async collections, queries, and context managers, and move response operation and stream event classes to `webaiprovider.resources.response.operation` while keeping top-level exports.
- Update `ChatGPTModels` static catalog for GPT-6.2 (`GPT_6_2_AUTO`, `GPT_6_2_INSTANT`, `GPT_6_2_THINKING`, `GPT_5_6_THINKING_MINI`) and remove unlisted `GPT_6_AUTO` and `GPT_6_MINI` entries.
- Use a single `model=` argument for model and effort selection (`ModelRef`, `model_ref.efforts`, string queries, and selection policies), resolving synchronous lookups directly from the loaded catalog on the calling thread.
- Unify session model catalog caching (`ModelsCollection` and `AsyncModelsCollection`) with `MODEL_CATALOG_TTL`, reuse the catalog loaded at session opening for initial queries, and reuse verified per-account session/bootstrap snapshots across `open()` calls until credentials change, expire, pause, or are forgotten.
- Keep browser authentication in ChatGPT's auth module (`BrowserSession` constructed directly with a credential store or path), and define browser-cookie selection, validation, and persistence rules once per provider including known alternate session cookies.
- Standardize default English conversation titles (`New Chat`) and shared action labels across providers.
- Migrate to `flowevent` 2.0, `flowpipeline`, and `flowcoord`, and replace external state-machine and versioned-cache dependencies with minimal self-contained `StateMachine` and `BoundedCache` implementations in `webaiprovider.core`.
- Use `curl_cffi` (`>=0.17`) for `HttpSession`, `AsyncHttpSession`, and local browser debugging WebSockets, running default blocking HTTP requests, bounded incremental streams, and session status checks natively on the calling thread.
- Share incremental SSE and JSPB frame decoding under `webaiprovider.transport.frames`, speed up JSPB UTF-16 length counting in bounded surrogate-validated blocks, and report native DNS, connect, TLS, first-byte, and connection reuse timings when send diagnostics are enabled.
- Select stream milestones with `OperationEvent` in `wait_for()`, register persistent send/stream hooks on `chat.hooks` with shared `OperationHooks` / `AsyncOperationHooks` registration, and combine overlapping response reads via FlowCoord (`responses.list(fresh=True)` requests an independent read).
- Use stable snapshots for local collections, keep chat locks through terminal publication, reject same-thread mutations of paused sends, lock only the chat during moves, and publish confirmed project attachment changes under the project lock.
- Standardize bounded continuation caches across providers (keeping ChatGPT active node, model, and project and using lightweight Claude reads when preparing chats), read persisted attachment download ownership on demand, and run local file version checks and preflight off the event loop.
- Overlap general and project chat pagination within bounded concurrency, use smaller initial or project chat pages where appropriate, skip excluded records, reuse fixed async read/upload workers, and optimize unbounded Gemini and large Grok page queries.
- Optimize history decoding and memory usage across providers: skip redundant citation/single-part work, select the latest Grok branch in one pass, build only requested recent responses in bounded opens, reuse complete ChatGPT project creation responses, reduce Claude/Grok project edit readbacks, keep project options responsive during generation, normalize only selected turns for Gemini/Claude retry and edit, extract Gemini long-history media/sources faster, and preserve explicit Claude draft titles on interrupted first sends.
- Cancel unfinished ChatGPT project uploads on batch failure and verify attachments by remote file IDs; count Gemini send preparation against the synchronous stream deadline.
- Separate offline (`run_tests.py`) and live (`run_live_tests.py`) test suites, supporting `async` (default), `sync`, and `all` API modes, account request pacing, and distinct cleanup/rate-limit skip reporting.

### Removed

- Remove the legacy `webai_provider` namespace, its compatibility layer, the former `ProviderClient` adapter API, `chat.messages`, and the top-level `Page` export.
- Drop the `httpx` and `websocket-client` runtime dependencies and use `flowevent` for event delivery.
- Remove the shared sync/async event-loop bridge, compatibility wrappers, unused `ThreadedTransport` adapter, and legacy thread dispatch for synchronous hooks and events.
- Remove `ProviderTelemetry` (replaced by provider lifecycle events and `Response.timing`) and make internal coordination helpers private behind the event bus and operation hooks.
- Remove unused JSON serialization and duplicate cleanup journal routing from the live test runner.

### Fixed

- Guard Sentinel proof-of-work buffer sizing and final nonce boundaries, avoid null-pointer arithmetic for empty prefixes, initialize Windows performance-counter frequency safely across concurrent calls, and reuse stack storage for nonce suffixes.
- Drain active sync and async HTTP requests and streams before closing their clients, keep clients in use by another request alive during timeout recovery, finish in-progress async shutdowns when cancelled, reject awaiting shutdown from inside an active stream, and retain cleanup scopes after a failed close so callers can retry.
- Initialize the blocking HTTP client once during concurrent first access outside the initialization lock, release the synchronous call scheduler when rejecting foreign-loop awaitables, and wait for active raw HTTP requests and streams when closing a synchronous provider or its shared transport.
- Honor blocking stage deadlines during native curl polling and conversation lock acquisition, reject NaN timeouts, return immediately from `wait_for` when the requested event is already available, and publish one cancellation outcome when a send or driving iterator is cancelled.
- Publish provider opening events before session preparation, reject transport requests after failed cleanup until closed, deliver synchronous events on the calling thread without blocking independent callers, and return concrete chat and message resources from `WebAIProvider.ask()`.
- Keep a stable snapshot for warm synchronous model reads during catalog invalidation, invalidate the loaded model catalog after reauthentication, and resolve exact model and effort IDs before display-name matches.
- Serialize per-conversation sends, lock current source and selected destination snapshots during chat moves, coordinate project mutations with targeted readbacks without replaying incomplete updates, and cancel/drain sibling listings when a top-level or project listing fails under `include_projects=True`.
- Preserve triggering user messages, local drafts, and reconciled remote IDs in history, prefer ChatGPT's active branch when both branch maps and flat lists exist, exclude internal retry, edit, tool, and system records from response turns, and delete local turns by stable IDs when passed a copied message or response.
- Preserve Claude web search sources across live output and saved history, and resolve Claude retry and edit targets by active native message identity when stream and history block indexes differ.
- Report Gemini sign-in redirects as authentication failures without following them or exposing redirect parameters, distinguish server-side generation rejections from transport errors, isolate Gemini file uploads from account cookies, retain continuity cookies and escaped bootstrap fields, and refresh blocking Gemini credentials when due.
- Ignore malformed Grok attachment metadata, infer `.webp` and generated image formats from filenames (including on Windows Python 3.10), and deduplicate file references as the stream arrives.
- Normalize provider stream errors and rate-limit responses with per-account `Retry-After` cooldowns, bound parallel attachment uploads, and batch routine credential writes while persisting critical session changes promptly.
- Run live API tests with isolated sessions on Python 3.10 (reusing shared sessions on 3.11+), persist refreshed live-test cookies only after session acceptance, verify sent/edited responses by remote identity, and run `test_core` / `test_runners` cleanly in isolated wheel/sdist test directories.

### Security

- Disable ambient proxy configuration by default for internal HTTP clients, enforce fixed origins and redirect restrictions, validate and pin public addresses for provider downloads, bound response bodies, and sanitize download and upload errors to keep signed URL parameters out of exceptions.
- Isolate signed uploads from account credentials, validate local files before use, and serialize credential file access across threads and processes.

## [1.3-beta] - 2026-11-06

### Added

- Canonical facade `webai_provider.api` (re-exported by `webai_provider/__init__.py`) providing clean public exports for all providers, models, protocols, accounts, transformers, and utilities.
- Dedicated quarantine module `webai_provider.compat` isolating deprecated backwards-compatibility shims for future v2.0 removal.
- Consolidated `webai_provider.accounts` package unifying profile discovery, cookie filtering, SQLite WAL snapshotting with `webai-profile-` temp prefixes, and session importing.
- Hardened `NativeDownloadClient` with SSRF and link-local/cloud metadata IP protection (`169.254.169.254`).
- Sensitive URL query parameter and userinfo credential redaction with `redact_sensitive_url`.
- Implement Stage 3 identity, cookie, and networking layer across `webai_provider.accounts`, `webai_provider.auth`, and `webai_provider.transport`:
  - `accounts`: typed `WebAIAccount` entity, `CredentialStore` protocol, `FileCredentialStore` with atomic replace, fsync, and 0o600 file permissions, and thread-safe `MemoryCredentialStore`.
  - `auth`: `ProviderCookieFilter` with origin enforcement and character sanitation, `CookieReader` profile discovery, and unified `import_browser_session`.
  - `transport`: origin-scoped `HttpSession` (with `WebSession` alias), RFC HTTP-Date and delta-seconds `parse_retry_after`, `calculate_backoff`, `RetryPolicy`, and `BoundedWorkPool` offloading payloads >= 256KB from the event loop.
- Add modular streaming framers in `webai_provider.framers`: `SSEFramer` for RFC-compliant Server-Sent Events with keep-alive skipping, and `JSPBFramer` for Gemini batchexecute Protobuf-over-JSON length-prefixed stream decoding.
- Add streaming text and citation transformers in `webai_provider.transformers`: `StreamReconciler` for diff-based snapshot reconciliation, `extract_citations` / `sources_from` for unified web/file citations, and `GrokTextFilter` / `clean_render_markup` / `strip_protocol_tags` for protocol and render markup sanitation.
- Expand core error hierarchy in `webai_provider.errors`: introduce unified `StreamError`, `RequestNotSentError`, `NetworkError`, and `AuthenticationError` base classes.
- Create dedicated `providers.grok.errors` module with `GrokError`, `GrokStreamError`, and `GrokCompatibilityError`.
- Consolidate common provider base layer in `webai_provider.base`: introduce `ProviderAdapter` replacing `Backend` protocol and `OptionalFeatures` mixin.
- Integrate EventFlow concurrency, cache, and resilience primitives in `webai_provider.core`:
  - `MultiDimensionBoundedCache`: dual-bounded (entry count and character size) cache with TTL expiration.
  - `ConcurrencyCoordinator`: fine-grained keyed concurrency limiting (`KeyedConcurrencyLimiter`) and single-flight request coalescing (`SingleFlight`).
  - `ProviderResilienceRegistry`: adaptive cooldown tracking (`CooldownRegistry`) and fail-fast circuit breaking (`CircuitBreaker`).
  - `ProviderResourceScope`: deterministic async task and resource cleanup scopes (`AsyncTaskScope`, `AsyncResourceScope`).
  - `SyncPortalBridge`: bidirectional sync-async loop portal bridge for off-loop thread orchestration.
- Introduce typed profile error hierarchy (`ProfileError`, `ProfileNotFoundError`, `ProfileKeyringError`, `ProfileDatabaseError`, `ProfilePermissionError`, `ProfileTimeoutError`, `ProfileDependencyError`, `ProfileDecryptionError`, `ProfileSessionNotFoundError`, `ProfileInvalidResultError`) replacing string-based failure lookups.

### Changed

- Optimize Gemini streaming performance by yielding SSE chunks outside `self._gate` lock, matching Grok's non-blocking concurrency pattern and eliminating stalls on concurrent tab interactions.
- Accelerate Gemini model discovery by parallelizing GraphQL catalog queries and batchexecute `otAQ7b` RPC via `asyncio.gather`, reducing catalog turnaround by ~400–600 ms.
- Accelerate UTF-16 payload buffer scanning in Gemini `Frames` with a C-speed BMP fast path slice, speeding up per-chunk processing up to 26x over character-by-character scans.
- Retain candidate response IDs (`rcid`) across trailing chunk frames in Gemini `generate()`, allowing continuation metadata caching to succeed and completely eliminating redundant `hNvQHb` RPC round-trips (saving 500–1,500 ms on every continuation turn).
- Prevent premature cache invalidation in `GeminiWebAIProvider._take_chat_metadata()` and add `prepare_next_turn()` for LRU ordering.
- Mark session activity fresh upon initialization, avoiding blocking `sync_activity()` network calls on initial user turns.
- Optimize Sentinel Proof-of-Work solver by pre-encoding JSON buffer segments and amortizing timing measurements to once per 128 iterations.
- Reuse persistent `json.JSONDecoder` instance across frames in `JSPBFramer`.
- Optimize `SSEFramer` with C-accelerated line scanning (`find`) handling CRLF, standalone CR, and split chunk boundaries with zero byte-by-byte loop overhead.
- Keep provider capability state and descriptions in `base.py`; keep account session state in `accounts/status.py`.
- Refactor `ProviderClient` parameters, local variables, and test doubles to replace legacy `backend` naming with `adapter`.
- Enhance `NativeDownloadClient` with hostname validation and resilient default timeout configuration.
- Expand `CredentialContractTests` to verify memory store injection across all four bundled providers (ChatGPT, Claude, Gemini, Grok).
- Move standalone utility modules (`cdp.py`, `timing.py`, `files.py`, `history.py`, `attachments.py`) into the dedicated `webai_provider.utils` package.
- Re-export unified provider error classes across `providers.chatgpt.errors`, `providers.claude.errors`, `providers.gemini.errors`, and `providers.grok.errors`.
- Migrate package layout to a clean, flat `webai_provider` root directory without requiring a `src/` wrapper or setuptools package mapping hacks.
- Group bundled provider adapters (ChatGPT, Claude, Gemini, Grok) under the canonical `webai_provider.providers` subpackage.
- Standardize `pyproject.toml` configuration using `[tool.setuptools.packages.find]` for `webai_provider*` and `known-first-party = ["webai_provider"]`.

### Fixed

- Default optional-reasoning models (such as Gemini 4 Argon) to fast generation mode without reasoning, and cache discovered model catalog across connections to eliminate pre-send discovery overhead.
- Omit `ConversationBound` on existing conversation turns to resolve Gemini continuation 403 Forbidden errors.
- Fix Gemini model catalog discovery HTTP 403 Forbidden errors by switching GraphQL query execution from GET to POST with JSON payload, framework XSRF token header, and automatic token refresh.
- Preserve specific `chatgpt_sentinel_incompatible` error code by having `SentinelCompatibilityError` inherit directly from `ChatGPTError`.

### Removed

- Remove scattered root-level legacy compatibility modules (`auth/`, `session.py`, `messages.py`, `projects.py`, `profiles.py`), isolating legacy fallback shims exclusively in `webai_provider.compat`.
- Remove ad-hoc `webai_provider.contracts` module and legacy `Backend` protocol naming in favor of `ProviderAdapter`.
- Remove legacy `[tool.setuptools.package-dir]` virtual path mappings and `providers = "."` hacks.
- Remove runtime `sys.modules` monkey-patching from provider initialization.
- Remove deprecated `__verison__` backward-compatibility typo alias from public exports.
- Remove static `PROFILE_FAILURES` dictionary in favor of the typed profile error hierarchy.

## [1.2-beta] - 2026-11-05

### Added

- Support user message editing on Grok through its parent-response tree branching contract.
- Route image attachments to `imageAttachments` on Grok to enable multi-modal vision model analysis.
- Preserve and deduplicate both file and image attachments when editing user prompts or loading conversation history on Grok.
- Expose `__version__` and `__verison__` package version identifiers on the top-level `providers` namespace.

### Changed

- Defer Grok web-search citation resolution to stream completion, avoiding repeated per-chunk tree traversals and deduplicating citation results in $O(1)$ time.
- Map Grok `RATE_LIMIT_EXCEEDED`, `TOO_MANY_REQUESTS`, `QUOTA`, and textual cooldown errors directly to typed `RateLimited` exceptions with parsed retry delays.
- Intercept HTTP 3xx redirect responses during `WebSession.check` to immediately raise `AccountPaused` when web sessions expire.
- Omit retry and edit actions on Grok temporary chats across live streaming and loaded conversation history.
- Update SiopeChat integration guidance for its pinned PyPI dependency; no provider submodule is required.

### Fixed

- Prevent premature tag termination in `GrokTextFilter` by ignoring `>` characters located inside attribute quotes.
- Ensure deterministic leaf selection in Grok response trees by sorting sibling leaf nodes chronologically by creation timestamp.
- Add null-safety guards for Grok conversation, workspace, and workspace file endpoints when server payloads return `null` lists.
- Guard against missing MIME metadata when inspecting Grok attachment structures.

## [1.1-beta] - 2026-11-05

### Added

- Add Grok web-session support with server-validated authentication, account-specific model discovery, conversation history and streaming, retry, workspace instructions and resources, chat membership operations, published thinking summaries, and web-search citations. Workspace source uploads are limited to 3 MiB; unsupported actions remain outside its declared capabilities.

- Support Grok document attachments through the web upload endpoint, with bounded file and prompt sizes.
- Expose confirmed ChatGPT and Grok remote generation activity from conversation history; use a start time only when the provider returns one.

### Changed

- Parse both delta-seconds and HTTP-date `Retry-After` values so account cooldowns follow the provider's stated rate-limit window.

- Reduce per-chunk Grok protocol-filter work and consolidate stream finalization. Preserve authoritative text arriving after the first completion event, keep output buffers appendable, and report in-stream authentication failures through the typed session contract.
- Join account-available Grok chat modes with the server's model catalog to display names such as Grok 3 and route the matching model and mode, including server-defined model IDs without a fixed model or subscription list. Preserve the selected mode's reasoning policy instead of forcing reasoning off. Fetch both catalogs concurrently and reuse their cache; exclude unsupported interactive Build, Imagine and Voice workflows from chat selection.
- Show Grok chat modes with the provider name, remove internal render and tool-card markup from live and loaded text, and trim leading response whitespace.
- Use Grok's account-scoped chat-mode catalog, expose only modes marked available by the server, and keep the server default only when it is selectable.
- Verify Grok sessions through its authenticated user-settings resource instead of assuming private auth-status payload fields.
- Reduce Grok send preparation by reusing a recently confirmed response ID and fetching compact response-node metadata on cache misses; retries still validate against full active-branch history.
- Document Python 3.10 as the minimum version for ChatGPT, Gemini, Claude and Grok clients.
- Keep provider failures inside the shared typed error contract, expose account identity in the provider protocol, and add an explicit account preparation entry point.
- Start the existing ChatGPT Sentinel prewarm in the background for the selected account before its first send. Add provider-gate wait to opt-in send timings; validation behavior is unchanged.
- Measure Gemini and Claude catalog, preparation, history, SSE and first-text stages in the content-free opt-in send timing context.

### Fixed

- Set Markdown workspace uploads to `text/markdown` consistently instead of relying on platform MIME databases.
- Stream Grok responses concurrently outside the send preparation lock, parse multi-line SSE `data:` payloads while safely ignoring keep-alive comments, slice buffered filter text in one operation instead of character-by-character, and preserve user file attachments in conversation history.
- Retry Grok chat workspace moves with backoff to handle server eventual consistency.
- Apply partial Grok workspace updates without a duplicate read, allow instructions on project creation, remove file resources by their path even when an asset ID is present, and reuse verified resource metadata for deletion. Reject empty, oversized or duplicate source uploads before mutation and validate file-list responses before reporting success.
- Bound Grok stream lines before buffering them and clear verified-session state when a stream reports an expired login.
- Limit Grok model selection to the authenticated account's chat models and send its catalog-provided model mode. Use the supported regeneration flag for retries.

- Attach Claude web-search results to the answer sources during streaming and when loading saved conversations.

### Removed

- Remove unused CDP and readiness options from the Claude provider constructor.

## [1.0-beta] - 2026-11-03

### Added

- Add an asynchronous `ProviderClient` and account-scoped `Backend` for ChatGPT,
  Gemini and Claude web sessions, with model and effort discovery.
- Add browser-profile session import for Chromium, Firefox and Zen profiles,
  plus Safari cookie reading on macOS and local CDP session capture.
- Add provider-owned conversation history, projects and workspaces, including
  Gemini notebooks and their instructions, sources and media.
- Add message edit, retry and branch operations where each provider supports
  them, plus ChatGPT response versions and stream events for text, replacement
  text, citations, files, published thinking and response metadata.
- Add Claude incognito conversations.
- Add authenticated upload and download resolution for provider files,
  generated media and sandbox outputs.
- Add caller-owned credential stores, account isolation and explicit
  authentication checks.

### Changed

- Keep credentials, connection pools, catalogs, conversations and concurrent
  work scoped to the owning provider account.
- Reuse HTTP sessions and validated conversation state where safe; cache model
  catalogs and provider continuation metadata to avoid duplicate work.
- Prepare eligible ChatGPT send validation and Gemini continuation state ahead
  of the next request, with bounded cache lifetimes and explicit invalidation.
- Deliver streamed responses incrementally with bounded buffers and provider
  event parsing; keep cancellation and ambiguous-send behavior explicit.
- Use Gemini's bundled HTTPS transport and a native Python ChatGPT Sentinel
  runtime. Browser discovery, profile reads and local CDP access also run in
  Python.
- Keep provider dependencies in the standalone distribution and development
  tools optional; SiopeChat declares the runtime dependencies it needs while
  its wheel still bundles the provider import package.
- Expose provider capabilities and machine-readable errors through shared
  contracts while retaining provider-specific request and response behavior.

### Fixed

- Correct ChatGPT conversation routes, active-branch history, stream boundaries
  and reconciliation when response metadata is incomplete.
- Correct Gemini history and stream parsing, turn identity, model routing,
  notebook context, effort identifiers, continuation expiry and retries of
  earlier responses.
- Recover Claude workspace and model discovery when the saved workspace is
  stale, while preserving unambiguous account selection.
- Preserve account and conversation identity during concurrent reads, retries,
  cancellation, uploads and downloads; do not replay an ambiguous send.
- Resolve protected provider files with the owning account and keep credentials
  scoped to approved origins.
- Bound browser-profile, CDP and streaming input; report compatibility failures
  without exposing cookie values, tokens or raw sensitive responses.

### Security

- Validate imported sessions before replacing saved credentials and keep
  provider cookies scoped to the selected account and origin.
- Validate download destinations and redirects, enforce response size limits,
  and avoid forwarding credentials across origins.
- Bound profile, CDP and challenge inputs and fail explicitly when a required
  provider challenge is unsupported.

### Removed

- Remove the Node.js and QuickJS runtime paths, obsolete Sentinel wrappers and
  cache plumbing, and retired browser-based conversation transports.
- Remove compatibility entry points that are no longer part of the standalone
  provider API.

### Maintenance

- Expand provider contract, streaming, history, profile, upload and packaging
  regression coverage, including installed wheel and source-archive smoke
  checks on Python 3.10 and 3.14; run source checks on Linux, macOS and Windows.
- Keep the provider build, lint, package metadata and test checks in a
  standalone GitHub Actions workflow.
