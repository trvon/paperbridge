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

# Export only the C API. Zig's runtime also defines __stack_chk_guard, with a
# fixed value, and the *_chk functions. The whole program would use those
# instead of the ones of the system.
library=$work/out/lib/libzpdf_capi.a
rm -f "$output"
if [ "$(uname)" = Darwin ]; then
  cc -r -nostdlib -mmacosx-version-min=14.0 "-Wl,-all_load,$library" \
    '-Wl,-exported_symbol,_zpdf_*' -o "$work/zpdf.o"
else
  ld -r --whole-archive "$library" -o "$work/zpdf.o"
  objcopy --wildcard --keep-global-symbol='zpdf_*' "$work/zpdf.o"
fi
ar rcs "$output" "$work/zpdf.o"
