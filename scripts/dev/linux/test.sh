#!/usr/bin/env bash
# Build and test the C++ release on Linux in a container.
# Usage: scripts/dev/linux/test.sh [linux/amd64|linux/arm64] [TEST_NAME...]
set -euo pipefail
cd "$(dirname "$0")/../../.."
platform="${1:-linux/amd64}"
shift || true
name="paperbridge-linux-${platform#*/}"
build_flags=(-q)
if [[ -n "${CI:-}" ]]; then
  build_flags=(--progress=plain)
fi
[[ "$(uname)" != Linux ]] || build_flags+=(--network=host)
docker build "${build_flags[@]}" --platform "$platform" -t "$name" scripts/dev/linux >/dev/null
# The work tree is read-only for the container. The libraries and the program are kept.
out="$PWD/target/cpp-${platform/\//-}"
mkdir -p "$out"
docker run --rm --platform "$platform" -v "$PWD:/src:ro" \
  -v "$name-conan:/root/.conan2" -v "$out:/out" "$name" bash -euc '
    mkdir -p /work/tree && cd /src
    tar c --exclude=./target --exclude=./.git --exclude=./subprojects/zpdf --exclude=./node_modules . \
      | tar x -C /work/tree
    cd /work/tree
    conan profile detect --exist-ok >/dev/null 2>&1
    trap "cp target/cpp-dist/paperbridge-cpp /out" EXIT
    scripts/dev/linux/build.sh "$@"' - "$@"
