#!/bin/sh
set -eu
cd "$(dirname "$0")"
base=https://dl-cdn.alpinelinux.org/alpine/v3.22/main/aarch64
mkdir -p .deps/sysroot
fetch() {
    name=$1
    expected=$2
    curl -fsSL "$base/$name.apk" -o ".deps/$name.apk"
    printf '%s  %s\n' "$expected" ".deps/$name.apk" | shasum -a 256 -c -
    tar -xzf ".deps/$name.apk" -C .deps/sysroot usr
}
fetch mbedtls-dev-3.6.8-r0 3064272aa7111258045692a9d448c96686486bbbbb06f4ade7162debe44941e8
fetch mbedtls-static-3.6.8-r0 ad5080d85b46ef45643fd0da43dae3bb59ca89ffa96ebc9f420e5aa4a83a109a
