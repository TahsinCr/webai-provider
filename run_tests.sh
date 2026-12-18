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

RUN_C=0
RUN_PYTHON=0
RUN_RUST=0
RUN_NODE=0
USE_ASAN=0

usage() {
    cat <<'EOF'
Usage: ./run_tests.sh [options]

Runs offline test suites across C/C++, Python, Rust, and Node.js.
With no language flags, runs all four suites in order.

Options:
  --c        Run C/C++ tests
  --python   Run Python offline tests
  --rust     Run Rust workspace tests
  --node     Run Node.js and @webai-provider/browser-auth tests
  --asan     Run the C/C++ suite with the debug-asan preset
  -h, --help Show this help message
EOF
}

for arg in "$@"; do
    case "$arg" in
        --c) RUN_C=1 ;;
        --python) RUN_PYTHON=1 ;;
        --rust) RUN_RUST=1 ;;
        --node) RUN_NODE=1 ;;
        --asan) USE_ASAN=1 ;;
        -h|--help)
            usage
            exit 0
            ;;
        *)
            echo "Unknown option: $arg" >&2
            usage >&2
            exit 2
            ;;
    esac
done

if [ "$RUN_C" -eq 0 ] && [ "$RUN_PYTHON" -eq 0 ] && [ "$RUN_RUST" -eq 0 ] && [ "$RUN_NODE" -eq 0 ]; then
    RUN_C=1
    RUN_PYTHON=1
    RUN_RUST=1
    RUN_NODE=1
fi

if [ "$RUN_C" -eq 1 ]; then
    echo "==> [1/4] C/C++ core & addons"
    if [ "$USE_ASAN" -eq 1 ]; then
        WP_CMAKE_PRESET=debug-asan "$ROOT_DIR/tests/run_tests_c.sh"
    else
        WP_CMAKE_PRESET=release "$ROOT_DIR/tests/run_tests_c.sh"
    fi
fi

if [ "$RUN_PYTHON" -eq 1 ]; then
    echo "==> [2/4] Python SDK offline tests"
    "$PYTHON_BIN" "$ROOT_DIR/bindings/python/tests/run_tests.py"
fi

if [ "$RUN_RUST" -eq 1 ]; then
    echo "==> [3/4] Rust workspace tests"
    "$ROOT_DIR/bindings/rust/tests/run_tests_rust.sh"
fi

if [ "$RUN_NODE" -eq 1 ]; then
    echo "==> [4/4] Node.js & browser-auth tests"
    "$ROOT_DIR/bindings/nodejs/tests/run_tests_node.sh"
fi
