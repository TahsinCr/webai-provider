#!/usr/bin/env bash
# Build modern OpenSSL 3 + nghttp2 + libcurl 8 (with HTTP/2 and native WebSockets)
# inside manylinux_2_28 (AlmaLinux 8) containers so Linux wheels never bundle 2018
# OpenSSL 1.1.1k / libcurl 7.61.1 (which Cloudflare rejects with HTTP 403 and lacks
# native curl_ws_* WebSockets).
set -euo pipefail

PREFIX="${WP_DEPS_PREFIX:-/opt/wp-deps}"
OPENSSL_VER="3.5.0"
OPENSSL_SHA256="344d0a79f1a9b08029b0744e2cc401a43f9c90acd1044d09a530b4885a8e9fc0"
NGHTTP2_VER="1.65.0"
NGHTTP2_SHA256="f1b9df5f02e9942b31247e3d415483553bc4ac501c87aa39340b6d19c92a9331"
CURL_VER="8.13.0"
CURL_TAG="curl-8_13_0"
CURL_SHA256="4a093979a3c2d02de2fbc00549a32771007f2e78032c6faa5ecd2f7a9e152025"

STAMP_FILE="${PREFIX}/.wp-deps-stamp"
EXPECTED_STAMP="openssl=${OPENSSL_VER} nghttp2=${NGHTTP2_VER} curl=${CURL_VER} arch=$(uname -m)"

if [ -f "${STAMP_FILE}" ] && [ "$(cat "${STAMP_FILE}")" = "${EXPECTED_STAMP}" ] \
   && [ -f "${PREFIX}/lib/libcurl.so.4" ] && [ -f "${PREFIX}/lib/libssl.so.3" ] \
   && [ -f "${PREFIX}/lib/pkgconfig/libcurl.pc" ]; then
    echo "==> Using cached modern OpenSSL/nghttp2/libcurl in ${PREFIX}"
    exit 0
fi

JOBS="$(nproc 2>/dev/null || echo 4)"
WORKDIR="$(mktemp -d /tmp/wp-deps-build.XXXXXX)"
trap 'rm -rf "${WORKDIR}"' EXIT

download_and_verify() {
    local url="$1"
    local out="$2"
    local expected_sha="$3"
    echo "==> Downloading ${url}"
    curl -fsSL --retry 5 --retry-delay 2 -o "${out}" "${url}"
    echo "${expected_sha}  ${out}" | sha256sum -c -
}

mkdir -p "${PREFIX}"

# 1. OpenSSL 3.5.0
download_and_verify \
    "https://github.com/openssl/openssl/releases/download/openssl-${OPENSSL_VER}/openssl-${OPENSSL_VER}.tar.gz" \
    "${WORKDIR}/openssl.tar.gz" \
    "${OPENSSL_SHA256}"
tar -xzf "${WORKDIR}/openssl.tar.gz" -C "${WORKDIR}"
(
    cd "${WORKDIR}/openssl-${OPENSSL_VER}"
    ./config \
        --prefix="${PREFIX}" \
        --libdir=lib \
        --openssldir=/etc/pki/tls \
        shared no-tests no-docs no-apps \
        "-Wl,-rpath,${PREFIX}/lib"
    make -j"${JOBS}"
    make install_sw
)

# 2. nghttp2 1.65.0 (HTTP/2 library only)
download_and_verify \
    "https://github.com/nghttp2/nghttp2/releases/download/v${NGHTTP2_VER}/nghttp2-${NGHTTP2_VER}.tar.xz" \
    "${WORKDIR}/nghttp2.tar.xz" \
    "${NGHTTP2_SHA256}"
tar -xJf "${WORKDIR}/nghttp2.tar.xz" -C "${WORKDIR}"
(
    cd "${WORKDIR}/nghttp2-${NGHTTP2_VER}"
    ./configure \
        --prefix="${PREFIX}" \
        --libdir="${PREFIX}/lib" \
        --enable-lib-only \
        --disable-static \
        --enable-shared \
        CFLAGS="-O2" \
        LDFLAGS="-Wl,-rpath,${PREFIX}/lib"
    make -j"${JOBS}"
    make install
)

# 3. libcurl 8.13.0 (OpenSSL 3 + nghttp2 + zlib + WebSockets)
download_and_verify \
    "https://github.com/curl/curl/releases/download/${CURL_TAG}/curl-${CURL_VER}.tar.xz" \
    "${WORKDIR}/curl.tar.xz" \
    "${CURL_SHA256}"
tar -xJf "${WORKDIR}/curl.tar.xz" -C "${WORKDIR}"
(
    cd "${WORKDIR}/curl-${CURL_VER}"
    PKG_CONFIG_PATH="${PREFIX}/lib/pkgconfig" \
    CPPFLAGS="-I${PREFIX}/include" \
    LDFLAGS="-L${PREFIX}/lib -Wl,-rpath,${PREFIX}/lib" \
    ./configure \
        --prefix="${PREFIX}" \
        --libdir="${PREFIX}/lib" \
        --with-openssl="${PREFIX}" \
        --with-nghttp2="${PREFIX}" \
        --with-zlib \
        --enable-websockets \
        --disable-static \
        --enable-shared \
        --disable-docs \
        --disable-manual \
        --disable-ldap \
        --disable-ldaps \
        --disable-rtsp \
        --disable-dict \
        --disable-telnet \
        --disable-tftp \
        --disable-pop3 \
        --disable-imap \
        --disable-smb \
        --disable-smtp \
        --disable-gopher \
        --disable-mqtt \
        --disable-ftp \
        --without-libpsl \
        --without-libidn2 \
        --without-librtmp \
        --without-libssh \
        --without-libssh2 \
        --with-ca-fallback
    make -j"${JOBS}"
    make install
)

echo "${EXPECTED_STAMP}" > "${STAMP_FILE}"
LD_LIBRARY_PATH="${PREFIX}/lib" "${PREFIX}/bin/curl" --version | head -n 2
