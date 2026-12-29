#!/usr/bin/env bash
# Build and test the macOS release. Usage: build.sh [arm64|x86_64] [TEST...]
set -euo pipefail
cd "$(dirname "$0")/../../.."
export PAPERBRIDGE_ARCH="${1:-arm64}" MACOSX_DEPLOYMENT_TARGET=14.0
shift || true
build="target/cpp-macos-$PAPERBRIDGE_ARCH"
libraries="$PWD/$build-deps"
conan install . -pr:h conan/hardened -pr:h conan/macos -pr:b default -of "$libraries" --build=missing
# Only the system's own libcurl and SQLite, not those of Homebrew.
export PKG_CONFIG_PATH="$libraries"
machine=()
[[ "$PAPERBRIDGE_ARCH" == "$(uname -m)" ]] || machine=(--cross-file "conan/macos-$PAPERBRIDGE_ARCH.ini")
if [[ ! -d "$build" ]]; then
  env -u CPPFLAGS -u LDFLAGS CC=/usr/bin/clang CXX=/usr/bin/clang++ meson setup "$build" ${machine[@]+"${machine[@]}"} \
    --buildtype=release -Db_lto=true -Db_lto_mode=thin -Dcpp_link_args=-Wl,-dead_strip
fi
meson compile -C "$build"
test_flags=(--timeout-multiplier=4 --print-errorlogs)
[[ -z "${CI:-}" ]] || test_flags+=(--num-processes 2)
meson test -C "$build" "${test_flags[@]}" "$@"
