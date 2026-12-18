#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)"
CORE_LIB_DIR="${WP_CORE_LIB_DIR:-$ROOT_DIR/build/release}"

if [ ! -d "$CORE_LIB_DIR" ]; then
    WP_CMAKE_PRESET=release "$ROOT_DIR/tests/run_tests_c.sh"
fi

cd "$ROOT_DIR"
WP_CORE_LIB_DIR="$CORE_LIB_DIR" cargo test --workspace
