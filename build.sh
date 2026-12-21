#!/bin/sh
set -eu
cd "$(dirname "$0")"

if [ -z "${XREAL_MBEDTLS_ROOT:-}" ]; then
    if [ -d "$PWD/.deps/sysroot" ]; then
        XREAL_MBEDTLS_ROOT="$PWD/.deps/sysroot"
    elif [ -d "$PWD/../xreal-steamlink/.deps/sysroot" ]; then
        XREAL_MBEDTLS_ROOT="$PWD/../xreal-steamlink/.deps/sysroot"
    else
        echo "Missing mbedTLS sysroot. Run ./fetch-deps.sh or set XREAL_MBEDTLS_ROOT." >&2
        exit 1
    fi
fi

OPUS_FLAGS=""
OPUS_LIBS=""
if [ -n "${XREAL_OPUS_ROOT:-}" ] && [ -f "$XREAL_OPUS_ROOT/lib/libopus.a" ]; then
    OPUS_FLAGS="-DHAVE_OPUS -isystem $XREAL_OPUS_ROOT/include -isystem $XREAL_OPUS_ROOT/include/opus"
    OPUS_LIBS="$XREAL_OPUS_ROOT/lib/libopus.a"
elif [ -f "$PWD/.deps/opus/lib/libopus.a" ]; then
    OPUS_FLAGS="-DHAVE_OPUS -isystem $PWD/.deps/opus/include -isystem $PWD/.deps/opus/include/opus"
    OPUS_LIBS="$PWD/.deps/opus/lib/libopus.a"
fi

mkdir -p dist

# Static AArch64 musl binary for XREAL One Pro (Cortex-A53, Linux 4.9.38)
# shellcheck disable=SC2086
zig cc -target aarch64-linux-musl -mcpu=cortex_a53 -static -pthread -O2 -s \
    -std=gnu11 -Wall -Wextra -Werror -D_GNU_SOURCE \
    -I src -isystem "$XREAL_MBEDTLS_ROOT/usr/include" $OPUS_FLAGS \
    src/*.c \
    "$XREAL_MBEDTLS_ROOT/usr/lib/libmbedtls.a" \
    "$XREAL_MBEDTLS_ROOT/usr/lib/libmbedx509.a" \
    "$XREAL_MBEDTLS_ROOT/usr/lib/libmbedcrypto.a" \
    "$XREAL_MBEDTLS_ROOT/usr/lib/libeverest.a" \
    "$XREAL_MBEDTLS_ROOT/usr/lib/libp256m.a" \
    $OPUS_LIBS -lm \
    -o dist/xreal-boosteroid

ls -lh dist/xreal-boosteroid
