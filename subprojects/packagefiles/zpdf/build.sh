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
case "$*" in
*windows*)
  # Objects for Windows cannot be merged, so only these get another name.
  library=$(find "$work/out/lib" -name '*zpdf_capi*' \( -name '*.a' -o -name '*.lib' \) | head -1)
  "${OBJCOPY:-x86_64-w64-mingw32-objcopy}" --redefine-sym __stack_chk_guard=zpdf_stack_chk_guard \
    --redefine-sym __stack_chk_fail=zpdf_stack_chk_fail "$library" "$output"
  exit
  ;;
esac
if [ "$(uname)" = Darwin ]; then
  arch=${1#-Dtarget=}
  arch=${arch%%-*}
  cc -arch "$(echo "$arch" | sed s/aarch64/arm64/)" -r -nostdlib -mmacosx-version-min=14.0 "-Wl,-all_load,$library" \
    -Wl,-exported_symbol,_zpdf_open_memory \
    -Wl,-exported_symbol,_zpdf_close \
    -Wl,-exported_symbol,_zpdf_is_locked \
    -Wl,-exported_symbol,_zpdf_page_count \
    -Wl,-exported_symbol,_zpdf_set_page_decompress_limit \
    -Wl,-exported_symbol,_zpdf_extract_page \
    -Wl,-exported_symbol,_zpdf_free_buffer \
    -o "$work/zpdf.o"
else
  ld -r --whole-archive "$library" -o "$work/zpdf.o"
  objcopy \
    --keep-global-symbol=zpdf_open_memory \
    --keep-global-symbol=zpdf_close \
    --keep-global-symbol=zpdf_is_locked \
    --keep-global-symbol=zpdf_page_count \
    --keep-global-symbol=zpdf_set_page_decompress_limit \
    --keep-global-symbol=zpdf_extract_page \
    --keep-global-symbol=zpdf_free_buffer \
    "$work/zpdf.o"
fi
ar rcs "$output" "$work/zpdf.o"
