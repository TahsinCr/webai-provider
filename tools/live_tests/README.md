# `webai-provider` Two-Stage Live Test & VCR Replay Suite

This directory replaces the legacy Python live test suite with a **zero-duplication 2-stage architecture**:

1. **Stage 1 (`wp_live_tests`, native C++20)** — Hits real providers **once** (`chatgpt`, `claude`, `gemini`, `grok`), enforces pacing and cleanup journals, and records **sanitized** HTTP / SSE / WebSocket exchanges into Git-ignored `./data/recordings/<provider>.tape.jsonl` (`0600`).
2. **Stage 2 (`wp_replay_server` + 4-language parity runners)** — Replays those fresh tapes (plus synthetic fault-injection routes such as ChatGPT `/gizmos/proj_fb/files -> 404` fallback to `/gizmos/proj_fb`) through the **real C, Python, Rust, and Node.js bindings** (`origin_override = "http://127.0.0.1:<port>"`, `allow_private_ips = true`, `verify_tls = false`, dummy cookies, **0 remote requests**).

> Existing offline tests (`tests/`, `bindings/*/tests/`) and repo fixtures (including `fixtures/audio/sample_en.wav`) are unchanged.

## Quick Start

```bash
# Full 2-stage live test + 4-language parity matrix (all 4 providers)
./run_live_tests.sh

# Single provider live + replay parity
./run_live_tests.sh --provider chatgpt

# Instant offline Stage 2 replay parity across all 4 languages (0 remote calls)
./run_live_tests.sh --stage replay --provider chatgpt

# Subset of bindings or scenarios
./run_live_tests.sh --stage replay --provider chatgpt --binding c,rust,node
./run_live_tests.sh --stage live --provider claude --scenario models --scenario chats

# Clean up any leftover remote resources from an interrupted Stage 1 run
./run_live_tests.sh --recover --provider chatgpt

# Remove cached sanitized tapes
./run_live_tests.sh --clean-recordings
```

## Security & Local State

- `./.config/credentials.json` (Git-ignored, `0600`): optional private account cookie overrides. Defaults to default-browser auto-import when compiled with `WP_BUILD_ADDONS=ON`.
- `./data/recordings/<provider>.tape.jsonl` (Git-ignored, `0600`): sanitized VCR tapes with header allowlisting and JWT/Bearer/email redaction.
- `./data/live/cleanup-<provider>.json` (Git-ignored, `0600`): crash-safe cleanup journal; Stage 1 refuses to create new live resources if stale entries remain until `--recover` clears them.
- `./data/live/report.json` and `./data/live/parity_report.json` (Git-ignored, `0600`): machine-readable run reports.

## Layout

- `common/` — Shared C++20 helpers (`fs_util.hpp`, `credentials.*`, `journal.*`, `report.*`).
- `c_live_runner/` — Stage 1 native C++20 runner (`wp_live_tests`) with pacing gate.
- `replay_server/` — Stage 2 loopback HTTP/SSE/WS VCR + fault-injection server (`wp_replay_server`).
- `parity/` — Canonical parity runners for C (`wp_api_parity_c`), Python (`python_parity.py`), Rust (`rust_parity/`), and Node.js (`node_parity.mjs`), governed by `parity/scenarios_spec.md`.
