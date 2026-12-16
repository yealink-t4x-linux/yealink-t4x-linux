# SPDX-License-Identifier: AGPL-3.0-or-later
# Where an emulator image is built (emu/build.sh, docs/emu-protocol.md): Debian trixie, the
# system an emulator runs the image on. OpenSSL 3.5 for the web setup page's ML-KEM and ML-DSA;
# clang, lld, llvm, cmake for sip/build.sh, which builds baresip; mbedTLS and opus for apps.
FROM debian:trixie
RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
        build-essential git pkg-config zlib1g-dev libopus-dev libssl-dev libmbedtls-dev python3 \
        clang lld llvm cmake perl patch bzip2 xz-utils curl ca-certificates file \
    && rm -rf /var/lib/apt/lists/* \
    && git config --system --add safe.directory '*'
