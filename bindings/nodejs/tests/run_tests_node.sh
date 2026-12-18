#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)"
CORE_LIB_DIR="${WP_CORE_LIB_DIR:-$ROOT_DIR/build/release}"

if [ ! -d "$CORE_LIB_DIR" ]; then
    WP_CMAKE_PRESET=release "$ROOT_DIR/tests/run_tests_c.sh"
fi

run_node_gyp() {
    if command -v node-gyp >/dev/null 2>&1; then
        node-gyp configure build
    else
        npx --yes node-gyp configure build
    fi
}

cd "$ROOT_DIR"
if [ ! -f "$ROOT_DIR/build/Release/webaiprovider_native.node" ]; then
    WP_CORE_LIB_DIR="$CORE_LIB_DIR" run_node_gyp
fi
npm test

cd "$ROOT_DIR/bindings/nodejs/browser-auth"
if [ ! -f "$ROOT_DIR/bindings/nodejs/browser-auth/build/Release/webaiprovider_browser_auth_native.node" ]; then
    WP_CORE_LIB_DIR="$CORE_LIB_DIR" run_node_gyp
fi
npm test
