#!/usr/bin/env bash
# Build the Windows program on this machine and test it with Wine in a container.
# Usage: LLVM_MINGW=DIR scripts/dev/windows/test.sh [SUITE...]
# Wine is not Windows: the release job repeats the suites on Windows itself.
set -euo pipefail
cd "$(dirname "$0")/../../.."
: "${LLVM_MINGW:?Set LLVM_MINGW to the directory of llvm-mingw}"
scripts/dev/windows/build.sh
docker build -q --platform linux/amd64 -t paperbridge-windows scripts/dev/windows >/dev/null
logs="$PWD/target/windows-logs"
mkdir -p "$logs"
rm -f "$logs"/*.log
docker run --rm --platform linux/amd64 -v "$PWD:/src:ro" -v "$PWD/target/cpp-windows:/build:ro" \
  -v "$logs:/out" --tmpfs /tmp:exec paperbridge-windows bash -c '
    mkdir /tmp/copy && cd /src && cp -r --parents tests scripts src/cli docs/skill.md /tmp/copy
    exec bash /tmp/copy/scripts/dev/windows/run.sh "$@"' - "$@"
