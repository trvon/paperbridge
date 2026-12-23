#!/bin/sh
# build.sh SOURCE ZIG WORK_DIR OUTPUT [ZIG_OPTION...]
set -eu
mkdir -p "$3"
work=$(cd "$3" && pwd)
output=$(cd "$(dirname "$4")" && pwd)/$(basename "$4")
cd "$1"
zig=$2
shift 4
"$zig" build -Doptimize=ReleaseSafe --cache-dir "$work/cache" -p "$work/out" "$@"
cp "$work/out/lib/libzpdf_capi.a" "$output"
