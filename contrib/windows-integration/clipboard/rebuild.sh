#!/bin/bash
# Rebuild the ARM64 Windows SPICE guest agent on macOS.
set -euo pipefail
base=$(cd "$(dirname "$0")" && pwd)
out=${1:-"$base/rebuilt-vdagent.exe"}
case "$out" in /*) ;; *) out="$PWD/$out";; esac
stage=$(mktemp -d "${TMPDIR:-/tmp}/tart-spice-build.XXXXXX")
trap 'rm -rf "$stage"' EXIT
export SOURCE_DATE_EPOCH=1796231713
if [[ $# -ge 2 ]]; then
    toolchain=$(cd "$2" && pwd)
else
    archive=llvm-mingw-20261117-ucrt-macos-universal.tar.xz
    url=https://github.com/mstorsjo/llvm-mingw/releases/download/20261117/$archive
    curl --proto '=https' --fail --silent --show-error --location -o "$stage/$archive" "$url"
    (cd "$stage" && printf '%s  %s\n' '98d340bbb8d46b09ad6886ffba88bd9d5415e131c316de48e6bd7647377446aa' "$archive" | shasum -a 256 -c)
    mkdir "$stage/toolchain"
    tar -xJf "$stage/$archive" -C "$stage/toolchain" --strip-components 1
    toolchain="$stage/toolchain"
fi
"$toolchain/bin/aarch64-w64-mingw32-clang++" --version | grep -F '5b10d2d74929eae78912771222c9855af97496f4'
tar -xzf "$base/patched-source.tar.gz" -C "$stage"
cmake -G Ninja -S "$stage/upstream" -B "$stage/build" \
    -DCMAKE_SYSTEM_NAME=Windows -DCMAKE_SYSTEM_PROCESSOR=ARM64 \
    -DCMAKE_C_COMPILER="$toolchain/bin/aarch64-w64-mingw32-clang" \
    -DCMAKE_CXX_COMPILER="$toolchain/bin/aarch64-w64-mingw32-clang++" \
    -DCMAKE_RC_COMPILER="$toolchain/bin/aarch64-w64-mingw32-windres" \
    -DCMAKE_BUILD_TYPE=Release -DCMAKE_POLICY_VERSION_MINIMUM=3.5
cmake --build "$stage/build" --target vdagent
cp "$stage/build/vdagent.exe" "$out"
shasum -a 256 "$out"
