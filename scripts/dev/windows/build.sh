#!/usr/bin/env bash
# Build paperbridge.exe with llvm-mingw, on macOS, Linux or Windows.
set -euo pipefail
cd "$(dirname "$0")/../../.."
build=target/cpp-windows
export PATH="$LLVM_MINGW/bin:$PATH"
export PKG_CONFIG_PATH="$PWD/target/cpp-windows-deps" PKG_CONFIG_LIBDIR="$PWD/target/cpp-windows-deps"
conan install . -pr:h conan/hardened -pr:h conan/windows -pr:b default -of target/cpp-windows-deps --build=missing
# Meson remembers the libraries, so other ones need a fresh setup.
libraries=$(cat target/cpp-windows-deps/*.pc | cksum)
if [[ ! -f "$build/libraries" || "$libraries" != "$(cat "$build/libraries")" ]]; then
  fresh=()
  [[ ! -d "$build" ]] || fresh=(--wipe)
  meson setup "$build" ${fresh[@]+"${fresh[@]}"} --cross-file conan/windows.ini \
    --buildtype=release -Db_lto=true -Db_lto_mode=thin
  printf '%s\n' "$libraries" >"$build/libraries"
fi
meson compile -C "$build"
python3 -B tests/cpp/hardened.py "$build/paperbridge-cpp.exe"
