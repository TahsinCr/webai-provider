#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PRESET="${WP_CMAKE_PRESET:-release}"

cd "$ROOT_DIR"
cmake --preset "$PRESET" -DWP_ALLOW_FETCH_DEPS=ON
cmake --build --preset "$PRESET"
ctest --preset "$PRESET" --output-on-failure
