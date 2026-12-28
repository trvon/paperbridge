#!/usr/bin/env bash
# Runs in the container and in CI. The C++ library is linked in, so the program
# needs only glibc.
set -euo pipefail
cd "$(dirname "$0")/../../.."
build=target/cpp-dist
conan install . -pr:a conan/hardened -pr:a conan/linux -of target/cpp-static --build=missing
export PKG_CONFIG_PATH="$PWD/target/cpp-static"
meson setup "$build" --native-file conan/linux.ini --buildtype=release \
  -Db_lto=true -Db_lto_mode=thin
meson compile -C "$build"
meson test -C "$build" --print-errorlogs "$@"
