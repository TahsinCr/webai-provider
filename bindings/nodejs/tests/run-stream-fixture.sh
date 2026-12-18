#!/bin/sh
# Linux, from repository root. Never replace the SDK addon with a test double.
set -eu
: "${WP_CORE_LIB_DIR:?Set WP_CORE_LIB_DIR to the directory with libwebaiprovider.a}"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
mkdir -p "$tmp/build/Release" "$tmp/bindings/nodejs/tests" "$tmp/bindings/nodejs/webaiprovider"
cp bindings/nodejs/tests/stream_fixture.mjs "$tmp/bindings/nodejs/tests/"
cp bindings/nodejs/webaiprovider/*.js "$tmp/bindings/nodejs/webaiprovider/"
cc -std=c99 -O2 -shared -fPIC -DNAPI_VERSION=8 -DWP_STATIC=1 -I"${NODE_INCLUDE:-/usr/include/node}" \
  -Iinclude bindings/nodejs/tests/stream_fixture.c "$WP_CORE_LIB_DIR/libwebaiprovider.a" \
  -lcurl -llz4 -lyyjson -lcrypto -lstdc++ -lpthread -o "$tmp/build/Release/webaiprovider_native.node"
if [ "${1:-}" = "--baseline" ]; then
  sed -i 's/tokenInfo.iterator = true/tokenInfo.iterator = false/;s/acknowledge(token)$/undefined/' "$tmp/bindings/nodejs/webaiprovider/index.js"
  set -- --test-name-pattern='slow reader'
fi
UV_THREADPOOL_SIZE=2 timeout 35 node --expose-gc --test --test-reporter=tap "$@" "$tmp/bindings/nodejs/tests/stream_fixture.mjs"
