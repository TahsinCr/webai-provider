#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

if [ -x "$ROOT_DIR/.venv/bin/python" ]; then
    PYTHON_BIN="$ROOT_DIR/.venv/bin/python"
elif command -v python3 >/dev/null 2>&1; then
    PYTHON_BIN="python3"
else
    PYTHON_BIN="python"
fi

STAGE="all"
PROVIDERS=()
BINDINGS="c,python,rust,node"
WITH_OFFLINE=0
CLEAN_RECORDINGS=0
NO_FAULTS=0
LIVE_EXTRA_ARGS=()

usage() {
    cat <<'EOF'
Usage: ./run_live_tests.sh [options]

Two-stage zero-duplication live test & 4-language VCR replay parity runner:
  Stage 1 (wp_live_tests):  Native C++20 runner hits real providers once,
                            enforces pacing/cleanup journal, and records
                            sanitized tapes to ./data/recordings/<provider>.tape.jsonl
  Stage 2 (wp_replay_server): Replays recorded tapes + fault-injection routes
                            through C, Python, Rust, and Node.js bindings (0 remote requests).

Options:
  --stage live|replay|all    Stage to run (default: all)
  --provider <name>          chatgpt|claude|gemini|grok (repeatable; default: all 4)
  --binding <list>           Comma-separated: c,python,rust,node (default: all 4)
  --scenario <name>          Stage 1 scenario: models|chats|messages|projects|audio (repeatable)
  --account <alias>          Account alias in .config/credentials.json
  --browser <name>           Explicit browser for default-browser auto-import
  --all-models               Include full model catalog flag in Stage 1
  --deep-research            Enable opt-in deep research scenario in Stage 1
  --probe-audio-limits       Enable opt-in ChatGPT 4 MiB / 30s / TTL audio limit probe
  --no-record                Disable VCR tape recording during Stage 1
  --no-faults                Disable synthetic fault-injection routes in Stage 2
  --recover                  Run Stage 1 cleanup recovery only (./data/live/cleanup-*.json)
  --clean-recordings         Delete ./data/recordings/*.tape.jsonl before running (or exit if alone)
  --with-offline             Run ./run_tests.sh before Stage 1/2
  -h, --help                 Show this help message
EOF
}

ONLY_CLEAN=1
while [ $# -gt 0 ]; do
    case "$1" in
        --stage)
            STAGE="${2:-}"
            ONLY_CLEAN=0
            shift 2
            ;;
        --provider)
            PROVIDERS+=("${2:-}")
            ONLY_CLEAN=0
            shift 2
            ;;
        --binding)
            BINDINGS="${2:-}"
            ONLY_CLEAN=0
            shift 2
            ;;
        --scenario)
            LIVE_EXTRA_ARGS+=("--scenario" "${2:-}")
            ONLY_CLEAN=0
            shift 2
            ;;
        --account)
            LIVE_EXTRA_ARGS+=("--account" "${2:-}")
            ONLY_CLEAN=0
            shift 2
            ;;
        --browser)
            LIVE_EXTRA_ARGS+=("--browser" "${2:-}")
            ONLY_CLEAN=0
            shift 2
            ;;
        --all-models)
            LIVE_EXTRA_ARGS+=("--all-models")
            ONLY_CLEAN=0
            shift
            ;;
        --deep-research)
            LIVE_EXTRA_ARGS+=("--deep-research")
            ONLY_CLEAN=0
            shift
            ;;
        --probe-audio-limits)
            LIVE_EXTRA_ARGS+=("--probe-audio-limits")
            ONLY_CLEAN=0
            shift
            ;;
        --no-record)
            LIVE_EXTRA_ARGS+=("--no-record")
            ONLY_CLEAN=0
            shift
            ;;
        --no-faults)
            NO_FAULTS=1
            ONLY_CLEAN=0
            shift
            ;;
        --recover)
            STAGE="live"
            LIVE_EXTRA_ARGS+=("--recover")
            ONLY_CLEAN=0
            shift
            ;;
        --clean-recordings)
            CLEAN_RECORDINGS=1
            shift
            ;;
        --with-offline)
            WITH_OFFLINE=1
            ONLY_CLEAN=0
            shift
            ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            echo "Unknown option: $1" >&2
            usage >&2
            exit 2
            ;;
    esac
done

case "$STAGE" in
    live|replay|all) ;;
    *)
        echo "Invalid --stage '$STAGE' (expected live|replay|all)" >&2
        exit 2
        ;;
esac

if [ "$CLEAN_RECORDINGS" -eq 1 ]; then
    rm -f "$ROOT_DIR"/data/recordings/*.tape.jsonl
    echo "Cleaned $ROOT_DIR/data/recordings/*.tape.jsonl"
    if [ "$ONLY_CLEAN" -eq 1 ]; then
        exit 0
    fi
fi

if [ ${#PROVIDERS[@]} -eq 0 ]; then
    PROVIDERS=("chatgpt" "claude" "gemini" "grok")
fi

if [ "$WITH_OFFLINE" -eq 1 ]; then
    echo "==> [0/2] Offline test suites (./run_tests.sh)"
    bash "$ROOT_DIR/run_tests.sh"
fi

BUILD_DIR="$ROOT_DIR/build/release"
if [ ! -f "$BUILD_DIR/CMakeCache.txt" ]; then
    echo "==> Configuring CMake release build"
    cmake --preset release
fi

echo "==> Building native live/replay targets"
cmake --build "$BUILD_DIR" --target webaiprovider_shared wp_live_tests wp_replay_server wp_api_parity_c -j

RUST_PARITY_MANIFEST="$ROOT_DIR/tools/live_tests/parity/rust_parity/Cargo.toml"
RUST_PARITY_BIN="$ROOT_DIR/tools/live_tests/parity/rust_parity/target/debug/webai-parity-rust"
IFS=',' read -r -a BINDING_ARR <<< "$BINDINGS"

want_binding() {
    local target="$1"
    for b in "${BINDING_ARR[@]}"; do
        if [ "$b" = "$target" ]; then
            return 0
        fi
    done
    return 1
}

LIVE_RC=0
if [ "$STAGE" = "live" ] || [ "$STAGE" = "all" ]; then
    echo "==> [1/2] Stage 1: Native C++20 live provider tests + VCR recording"
    PROVIDER_ARGS=()
    for p in "${PROVIDERS[@]}"; do
        PROVIDER_ARGS+=("--provider" "$p")
    done
    set +e
    "$BUILD_DIR/wp_live_tests" "${PROVIDER_ARGS[@]}" "${LIVE_EXTRA_ARGS[@]}"
    LIVE_RC=$?
    set -e
fi

PARITY_RC=0
if [ "$STAGE" = "replay" ] || [ "$STAGE" = "all" ]; then
    if want_binding "rust"; then
        echo "==> Building Rust parity runner"
        WEBAIPROVIDER_LIB_DIR="$BUILD_DIR" cargo build --quiet --manifest-path "$RUST_PARITY_MANIFEST"
    fi

    echo "==> [2/2] Stage 2: 4-language VCR replay & fault-injection parity (0 remote requests)"
    mkdir -p "$ROOT_DIR/data/live"
    chmod 700 "$ROOT_DIR/data" "$ROOT_DIR/data/live" 2>/dev/null || true
    PARITY_LOG="$(mktemp)"
    SERVER_PID=""
    SERVER_OUT=""

    cleanup_replay() {
        if [ -n "$SERVER_PID" ] && kill -0 "$SERVER_PID" 2>/dev/null; then
            kill "$SERVER_PID" 2>/dev/null || true
            wait "$SERVER_PID" 2>/dev/null || true
        fi
        SERVER_PID=""
        if [ -n "$SERVER_OUT" ] && [ -f "$SERVER_OUT" ]; then
            rm -f "$SERVER_OUT"
        fi
        SERVER_OUT=""
    }
    trap 'cleanup_replay; rm -f "$PARITY_LOG"' EXIT

    export LD_LIBRARY_PATH="$BUILD_DIR:${LD_LIBRARY_PATH:-}"

    for prov in "${PROVIDERS[@]}"; do
        TAPE_PATH="$ROOT_DIR/data/recordings/${prov}.tape.jsonl"
        SERVER_ARGS=()
        if [ -f "$TAPE_PATH" ]; then
            SERVER_ARGS+=("--tape" "$TAPE_PATH")
        fi
        if [ "$NO_FAULTS" -eq 1 ]; then
            SERVER_ARGS+=("--no-faults")
        fi

        SERVER_OUT="$(mktemp)"
        "$BUILD_DIR/wp_replay_server" "${SERVER_ARGS[@]}" >"$SERVER_OUT" &
        SERVER_PID=$!

        PORT=""
        for _ in $(seq 1 50); do
            if [ -s "$SERVER_OUT" ]; then
                PORT="$(head -n 1 "$SERVER_OUT" | tr -d '[:space:]')"
                if [ -n "$PORT" ]; then
                    break
                fi
            fi
            if ! kill -0 "$SERVER_PID" 2>/dev/null; then
                break
            fi
            sleep 0.05
        done

        if [ -z "$PORT" ]; then
            echo "error: wp_replay_server failed to start for provider '$prov'" >&2
            cleanup_replay
            PARITY_RC=1
            continue
        fi

        ORIGIN="http://127.0.0.1:${PORT}"

        for b in "${BINDING_ARR[@]}"; do
            set +e
            case "$b" in
                c)
                    OUT="$("$BUILD_DIR/wp_api_parity_c" --origin "$ORIGIN" --provider "$prov")"
                    RC=$?
                    ;;
                python)
                    OUT="$("$PYTHON_BIN" "$ROOT_DIR/tools/live_tests/parity/python_parity.py" --origin "$ORIGIN" --provider "$prov")"
                    RC=$?
                    ;;
                rust)
                    OUT="$("$RUST_PARITY_BIN" --origin "$ORIGIN" --provider "$prov")"
                    RC=$?
                    ;;
                node)
                    OUT="$(node "$ROOT_DIR/tools/live_tests/parity/node_parity.mjs" --origin "$ORIGIN" --provider "$prov")"
                    RC=$?
                    ;;
                *)
                    echo "Unknown binding: $b" >&2
                    cleanup_replay
                    exit 2
                    ;;
            esac
            set -e
            if [ "$RC" -ne 0 ]; then
                PARITY_RC=1
            fi
            if [ -n "$OUT" ]; then
                printf '%s\n' "$OUT" >>"$PARITY_LOG"
            fi
        done

        cleanup_replay
    done

    "$PYTHON_BIN" - "$PARITY_LOG" "$ROOT_DIR/data/live/parity_report.json" <<'PY' || PARITY_RC=1
import json
import sys
from pathlib import Path

log_path, out_path = Path(sys.argv[1]), Path(sys.argv[2])
rows = []
for line in log_path.read_text(encoding="utf-8").splitlines():
    line = line.strip()
    if line.startswith("{"):
        rows.append(json.loads(line))

out_path.write_text(json.dumps({"results": rows}, indent=2) + "\n", encoding="utf-8")
try:
    out_path.chmod(0o600)
except OSError:
    pass

providers = []
bindings = []
matrix = {}
drift = []
failed_any = False
for r in rows:
    p = r["provider"]
    b = r["binding"]
    if p not in providers:
        providers.append(p)
    if b not in bindings:
        bindings.append(b)
    matrix[(p, b)] = r
    if r.get("failed", 0) > 0:
        failed_any = True

print("\n=== Stage 2 Parity Matrix (VCR Replay + Fault Injection) ===")
header = f"{'provider':<12}" + "".join(f"{b:<14}" for b in bindings)
print(header)
print("-" * len(header))
for p in providers:
    line = f"{p:<12}"
    check_sets = {}
    for b in bindings:
        r = matrix.get((p, b))
        if not r:
            line += f"{'—':<14}"
            continue
        ok = r["passed"]
        fl = r["failed"]
        tag = f"{ok}/{ok + fl}" + (" OK" if fl == 0 else " FAIL")
        line += f"{tag:<14}"
        check_sets[b] = {c["name"]: c["ok"] for c in r.get("checks", [])}
    print(line)
    if len(check_sets) > 1:
        ref_b = next(iter(check_sets))
        ref = check_sets[ref_b]
        for b, cs in check_sets.items():
            if cs != ref:
                drift.append((p, ref_b, ref, b, cs))

for r in rows:
    for c in r.get("checks", []):
        if not c.get("ok"):
            print(f"  [FAIL] {r['provider']}/{r['binding']} {c['name']}: {c.get('note', '')}")

if drift:
    print("  [PARITY DRIFT DETECTED]")
    for p, rb, rc, b, cs in drift:
        print(f"    {p}: {rb}={rc} vs {b}={cs}")
    sys.exit(1)

if failed_any:
    sys.exit(1)
PY
fi

if [ "$LIVE_RC" -ne 0 ]; then
    exit "$LIVE_RC"
fi
exit "$PARITY_RC"
