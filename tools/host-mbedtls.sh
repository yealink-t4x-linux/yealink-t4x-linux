#!/bin/sh
# SPDX-License-Identifier: AGPL-3.0-or-later
# mbedTLS 3.6 for this PC, for the TLS helper (tls/, docs/tls.md): the image's version, static, in PREFIX
# (default ~/.cache/t48-mbedtls-3.6.6). Ubuntu 24.04 has 2.28, which the helper does not speak.
#   tools/host-mbedtls.sh [PREFIX]  then  make -C tls check MBEDTLS=PREFIX
set -e
V=mbedtls-3.6.6
SHA=8fb65fae8dcae5840f793c0a334860a411f884cc537ea290ce1c52bb64ca007a
P=${1:-$HOME/.cache/t48-$V}
[ -f "$P/lib/libmbedtls.a" ] && { echo "$P"; exit 0; }
W=$(mktemp -d)
trap 'rm -rf "$W"' EXIT
curl -fsSL -o "$W/$V.tar.bz2" "https://github.com/Mbed-TLS/mbedtls/releases/download/$V/$V.tar.bz2"
echo "$SHA  $W/$V.tar.bz2" | sha256sum -c - >/dev/null
tar -C "$W" -xjf "$W/$V.tar.bz2"
make -C "$W/$V" -j"$(nproc)" lib CFLAGS="-O2" >/dev/null
mkdir -p "$P/lib" "$P/include"
cp "$W/$V"/library/*.a "$P/lib/"
cp -r "$W/$V/include/mbedtls" "$W/$V/include/psa" "$P/include/"
echo "$P"
